/*
 * Copyright (C) 2018 Sony Interactive Entertainment Inc.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 * notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 * notice, this list of conditions and the following disclaimer in the
 * documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY APPLE INC. AND ITS CONTRIBUTORS ``AS IS'' AND ANY
 * EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
 * WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
 * DISCLAIMED. IN NO EVENT SHALL APPLE INC. OR ITS CONTRIBUTORS BE LIABLE FOR ANY
 * DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
 * (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
 * LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON
 * ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
 * SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "config.h"
#include "CookieJarDB.h"
#include "CookieJar.h"

#include "CookieUtil.h"
#include "Logging.h"
#include "PublicSuffixStore.h"
#include "RegistrableDomain.h"
#include "SQLiteFileSystem.h"
#include "SQLiteTransaction.h"
#include "SameSiteInfo.h"
#include "Site.h"
#include <algorithm>
#include <cmath>
#include <wtf/DateMath.h>
#include <wtf/FileHandle.h>
#include <wtf/FileSystem.h>
#include <wtf/TZoneMallocInlines.h>
#include <wtf/URL.h>
#include <wtf/Vector.h>
#include <wtf/WallTime.h>
#include <wtf/text/MakeString.h>

namespace WebCore {

WTF_MAKE_TZONE_ALLOCATED_IMPL(CookieJarDB);

// At least 50 cookies per domain (RFC 6265 6.1, Limits). Past this, the
// oldest cookies of the domain are evicted when another is stored, as Chrome
// and Firefox do at 180 (they count per site; this counts per domain
// attribute). Extensions hear of it (cookies.onChanged, cause "evicted").
static constexpr int maximumCookiesPerDomain = 180;

#define CREATE_COOKIE_TABLE_SQL \
    "CREATE TABLE IF NOT EXISTS Cookie ("\
    "  name TEXT NOT NULL,"\
    "  value TEXT,"\
    "  domain TEXT NOT NULL,"\
    "  path TEXT NOT NULL,"\
    "  expires INTEGER NOT NULL,"\
    "  size INTEGER NOT NULL,"\
    "  session INTEGER NOT NULL,"\
    "  httponly INTEGER NOT NULL DEFAULT 0,"\
    "  secure INTEGER NOT NULL DEFAULT 0,"\
    "  created REAL NOT NULL DEFAULT 0,"\
    "  samesite INTEGER NOT NULL DEFAULT 0,"\
    "  partitionkey TEXT NOT NULL DEFAULT '',"\
    "  lastupdated INTEGER NOT NULL DEFAULT CURRENT_TIMESTAMP, "\
    "  UNIQUE(name, domain, path, partitionkey));"_s
#define CREATE_DOMAIN_INDEX_SQL \
    "CREATE INDEX IF NOT EXISTS domain_index ON Cookie(domain);"_s
#define CREATE_PATH_INDEX_SQL \
    "CREATE INDEX IF NOT EXISTS path_index ON Cookie(path);"_s
// The next expiry (scheduleCookieExpiration, after every change) and the
// expired-cookie sweep read persistent cookies by expiry: with this index that
// is one index probe, not a scan of the whole table (#206).
#define CREATE_EXPIRES_INDEX_SQL \
    "CREATE INDEX IF NOT EXISTS expires_index ON Cookie(session, expires);"_s
// A request's cookies can only be stored under the request's host (host-only
// cookies) or under "." + the host or one of its parent domains: all that
// CookieUtil::domainMatch() accepts. Asking for those domains by name uses
// domain_index; the GLOB '*.example.com' this replaced has a leading wildcard,
// so every request scanned the whole table (1.2 ms at 3,000 cookies, 4.8 ms
// at 10,000 on a Xeon; 0.04 ms this way). Unused slots are bound to NULL.
#define SEARCH_COOKIE_DOMAIN_SLOTS 8
#define SEARCH_COOKIES_BY_DOMAIN_SQL \
    "SELECT name, value, domain, path, expires, httponly, secure, session, created, samesite, partitionkey FROM Cookie "\
    "WHERE domain IN (?, ?, ?, ?, ?, ?, ?, ?) "\
    "AND (NOT ((session = 0) AND (expires <= ?))) "\
    "AND (httponly = COALESCE(NULLIF(?, -1), httponly)) "\
    "AND (secure = COALESCE(NULLIF(?, -1), secure)) "\
    "AND (session = COALESCE(NULLIF(?, -1), session)) "\
    "AND (partitionkey = '' OR partitionkey = ?) "\
    "ORDER BY length(path) DESC, created, rowid"_s
#define DOM_COOKIES_BY_DOMAIN_SQL \
    "SELECT name, value, domain, path, expires, httponly, secure, session, created, samesite, partitionkey FROM Cookie "\
    "WHERE domain IN (?, ?, ?, ?, ?, ?, ?, ?) AND httponly = 0 "\
    "AND (NOT ((session = 0) AND (expires <= ?))) "\
    "ORDER BY length(path) DESC, created, rowid"_s
#define SELECT_ALL_DOMAINS_SQL \
    "SELECT DISTINCT domain FROM Cookie;"_s
#define CHECK_EXISTS_COOKIE_SQL \
    "SELECT domain FROM Cookie WHERE partitionkey = '' AND ((domain = ?) OR (domain GLOB ?));"_s
#define CHECK_EXISTS_HTTPONLY_COOKIE_SQL \
    "SELECT name FROM Cookie WHERE name = ? AND domain = ? AND path = ? AND partitionkey = ? AND httponly = 1;"_s
#define SET_COOKIE_SQL \
    "INSERT INTO Cookie (name, value, domain, path, expires, size, session, httponly, secure, created, samesite, partitionkey) "\
    "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?) "\
    "ON CONFLICT(name, domain, path, partitionkey) DO UPDATE SET value=excluded.value, expires=excluded.expires, "\
    "size=excluded.size, session=excluded.session, httponly=excluded.httponly, secure=excluded.secure, "\
    "samesite=excluded.samesite, created=COALESCE(NULLIF(Cookie.created, 0), excluded.created), lastupdated=CURRENT_TIMESTAMP;"_s
#define SELECT_COOKIE_COLUMNS_SQL \
    "SELECT name, value, domain, path, expires, httponly, secure, session, created, samesite, partitionkey FROM Cookie "
#define DELETE_COOKIE_BY_NAME_DOMAIN_PATH_SQL \
    "DELETE FROM Cookie WHERE name = ? AND domain = ? AND path = ? AND partitionkey = ?;"_s
#define DELETE_COOKIE_BY_NAME_DOMAIN_SQL \
    "DELETE FROM Cookie WHERE name = ? AND domain = ? AND partitionkey = '';"_s
#define DELETE_ALL_SESSION_COOKIE_SQL \
    "DELETE FROM Cookie WHERE session = 1;"_s
#define DELETE_COOKIES_BY_DOMAIN_SQL \
    "DELETE FROM Cookie WHERE domain = ? ;"_s
#define DELETE_COOKIES_BY_DOMAIN_EXCEPT_HTTP_ONLY_SQL \
    "DELETE FROM Cookie WHERE (domain = ?) AND (httponly = 0);"_s
#define DELETE_ALL_COOKIE_SQL \
    "DELETE FROM Cookie;"_s


// If the database schema is updated:
// - Increment schemaVersion
// - Add upgrade logic in verifySchemaVersion to migrate databases from the previous schema version
static constexpr int schemaVersion = 3;


CookieJarDB::CookieJarDB(const String& databasePath)
    : m_databasePath(databasePath)
{
}

CookieJarDB::~CookieJarDB()
{
    m_cookieExpirationTimer = nullptr;
    closeDatabase();
    m_database.setDidBeginCheckedPtrDeletion();
}

void CookieJarDB::open()
{
    if (!m_database.isOpen()) {
        checkDatabaseCorruptionAndRemoveIfNeeded();
        openDatabase();
    }
}

bool CookieJarDB::openDatabase()
{
    if (m_database.isOpen())
        return true;

    auto result = tryOpenDatabase();
    if (!result && result.error() != DatabaseError::Unavailable && !isOnMemory()) {
        LOG_ERROR("Cookie database is corrupt or has an invalid schema, attempting to recreate the database");
        deleteAllDatabaseFiles();
        result = tryOpenDatabase();
    }

    if (!result) {
        closeDatabase();
        return false;
    }

    scheduleCookieExpiration();
    return true;
}

std::expected<void, CookieJarDB::DatabaseError> CookieJarDB::tryOpenDatabase()
{
    bool existsDatabaseFile = false;
    if (!isOnMemory())
        existsDatabaseFile = SQLiteFileSystem::ensureDatabaseFileExists(m_databasePath, false);

    if (!existsDatabaseFile && !isOnMemory() && !FileSystem::makeAllDirectories(FileSystem::parentPath(m_databasePath))) {
        LOG_ERROR("Unable to create the Cookie Database path %s", makeUTF8CString(m_databasePath));
        return makeUnexpected(DatabaseError::Unavailable);
    }

    if (!m_database.open(m_databasePath)) {
        LOG_ERROR("Failed to open cookie database %s: %s", makeUTF8CString(m_databasePath), m_database.lastErrorMsg());
        return makeUnexpected(errorForSQLiteResult(m_database.lastError()));
    }

    if (existsDatabaseFile) {
        if (auto result = checkDatabaseValidity(); !result)
            return result;
    }

    if (!isOnMemory() && !m_database.turnOnIncrementalAutoVacuum())
        LOG_ERROR("Unable to turn on incremental auto-vacuum (%d %s)", m_database.lastError(), m_database.lastErrorMsg());

    if (existsDatabaseFile) {
        if (auto result = verifySchemaVersion(); !result)
            return result;
        if (auto result = executeSQLStatement(m_database.prepareStatement(DELETE_ALL_SESSION_COOKIE_SQL)); !result)
            return result;
    } else {
        for (auto sql : { CREATE_COOKIE_TABLE_SQL, CREATE_DOMAIN_INDEX_SQL, CREATE_PATH_INDEX_SQL }) {
            if (auto result = executeSQLStatement(m_database.prepareStatement(sql)); !result)
                return result;
        }
        if (auto result = executeSQLStatement(m_database.prepareStatementSlow(makeString("PRAGMA user_version="_s, schemaVersion))); !result)
            return result;
    }

    m_database.setSynchronous(SQLiteDatabase::SyncNormal);

    // Also for databases made before the index existed.
    if (!executeSQLStatement(m_database.prepareStatement(CREATE_EXPIRES_INDEX_SQL)))
        LOG_ERROR("Unable to create the cookie expiry index (%d %s)", m_database.lastError(), m_database.lastErrorMsg());

    // create prepared statements
    for (auto sql : { SET_COOKIE_SQL, SEARCH_COOKIES_BY_DOMAIN_SQL, DOM_COOKIES_BY_DOMAIN_SQL, CHECK_EXISTS_COOKIE_SQL, CHECK_EXISTS_HTTPONLY_COOKIE_SQL, DELETE_COOKIE_BY_NAME_DOMAIN_PATH_SQL, DELETE_COOKIE_BY_NAME_DOMAIN_SQL, DELETE_COOKIES_BY_DOMAIN_SQL, DELETE_COOKIES_BY_DOMAIN_EXCEPT_HTTP_ONLY_SQL }) {
        if (auto result = createPrepareStatement(sql); !result)
            return result;
    }

    return { };
}

void CookieJarDB::closeDatabase()
{
    if (m_database.isOpen()) {
        m_statements.clear();
        m_database.close();
    }
}

static constexpr int primarySQLiteResultCode(int code)
{
    return code & 0xff;
}

CookieJarDB::DatabaseError CookieJarDB::errorForSQLiteResult(int code)
{
    switch (primarySQLiteResultCode(code)) {
    case SQLITE_CORRUPT:
    case SQLITE_FORMAT:
    case SQLITE_NOTADB:
        return DatabaseError::Corrupt;
    default:
        return DatabaseError::Unavailable;
    }
}

CookieJarDB::DatabaseError CookieJarDB::errorForSchemaResult(int code)
{
    if (primarySQLiteResultCode(code) == SQLITE_ERROR)
        return DatabaseError::InvalidSchema;

    return errorForSQLiteResult(code);
}

std::expected<void, CookieJarDB::DatabaseError> CookieJarDB::verifySchemaVersion()
{
    auto statement = m_database.prepareStatement("PRAGMA user_version"_s);
    if (!statement) {
        LOG_ERROR("Failed to prepare cookie database schema version query: %s", m_database.lastErrorMsg());
        return makeUnexpected(errorForSchemaResult(m_database.lastError()));
    }
    int resultCode = statement->step();
    if (resultCode != SQLITE_ROW) {
        LOG_ERROR("Failed to read cookie database schema version: %s", m_database.lastErrorMsg());
        return makeUnexpected(errorForSQLiteResult(resultCode));
    }
    int version = statement->columnInt(0);
    statement = nullptr;
    if (version == schemaVersion) {
        if (!m_database.prepareStatement("SELECT created, samesite, partitionkey FROM Cookie LIMIT 0"_s)) {
            LOG_ERROR("Failed to verify cookie database schema: %s", m_database.lastErrorMsg());
            return makeUnexpected(errorForSchemaResult(m_database.lastError()));
        }
        return { };
    }
    if (version < 0 || version > schemaVersion) {
        LOG_ERROR("Unsupported cookie database version: %d", version);
        return makeUnexpected(DatabaseError::InvalidSchema);
    }

    auto migrationError = [this] {
        LOG_ERROR("Failed to migrate the cookie database schema: %s", m_database.lastErrorMsg());
        return makeUnexpected(errorForSchemaResult(m_database.lastError()));
    };

    SQLiteTransaction transaction(m_database);
    transaction.begin();
    if (!transaction.inProgress())
        return makeUnexpected(errorForSQLiteResult(m_database.lastError()));
    // Version zero is the legacy, unversioned schema (the table exists:
    // checkDatabaseValidity() checked it).
    if (version <= 1) {
        if (!m_database.executeCommand("ALTER TABLE Cookie ADD COLUMN created REAL NOT NULL DEFAULT 0"_s)
            || !m_database.executeCommand("ALTER TABLE Cookie ADD COLUMN samesite INTEGER NOT NULL DEFAULT 0"_s))
            return migrationError();
    }
    if (version <= 2) {
        // SQLite cannot alter a UNIQUE constraint. Rebuild atomically, keeping
        // every old cookie in the unpartitioned jar and preserving row order.
        if (!m_database.executeCommand("ALTER TABLE Cookie RENAME TO CookieBeforePartitioning"_s)
            || !m_database.executeCommand(CREATE_COOKIE_TABLE_SQL)
            || !m_database.executeCommand("INSERT INTO Cookie (rowid, name, value, domain, path, expires, size, session, httponly, secure, created, samesite, lastupdated) SELECT rowid, name, value, domain, path, expires, size, session, httponly, secure, created, samesite, lastupdated FROM CookieBeforePartitioning"_s)
            || !m_database.executeCommand("DROP TABLE CookieBeforePartitioning"_s)
            || !m_database.executeCommand(CREATE_DOMAIN_INDEX_SQL)
            || !m_database.executeCommand(CREATE_PATH_INDEX_SQL))
            return migrationError();
    }
    // Update version
    if (auto result = executeSQLStatement(m_database.prepareStatementSlow(makeString("PRAGMA user_version="_s, schemaVersion))); !result)
        return result;
    transaction.commit();
    if (transaction.inProgress()) {
        LOG_ERROR("Failed to commit cookie database schema migration");
        return makeUnexpected(errorForSQLiteResult(m_database.lastError()));
    }
    return { };
}

String CookieJarDB::getCorruptionMarkerPath() const
{
    ASSERT(!isOnMemory());

    return makeString(m_databasePath, "-corrupted"_s);
}

void CookieJarDB::flagDatabaseCorruption()
{
    if (isOnMemory())
        return;

    auto handle = FileSystem::openFile(getCorruptionMarkerPath(), FileSystem::FileOpenMode::Truncate);
}

bool CookieJarDB::checkDatabaseCorruptionAndRemoveIfNeeded()
{
    if (!isOnMemory() && FileSystem::fileExists(getCorruptionMarkerPath())) {
        LOG_ERROR("Detected cookie database corruption, attempting to recreate the database");
        deleteAllDatabaseFiles();
        return true;
    }

    return false;
}

bool CookieJarDB::checkSQLiteReturnCode(int code)
{
    if (!m_detectedDatabaseCorruption && errorForSQLiteResult(code) == DatabaseError::Corrupt) {
        flagDatabaseCorruption();
        m_detectedDatabaseCorruption = true;
    }
    code = primarySQLiteResultCode(code);
    return code == SQLITE_OK || code == SQLITE_DONE || code == SQLITE_ROW;
}

std::expected<void, CookieJarDB::DatabaseError> CookieJarDB::checkDatabaseValidity()
{
    ASSERT(m_database.isOpen());

    if (!m_database.prepareStatement("SELECT name, value, domain, path, expires, size, session, httponly, secure, lastupdated FROM Cookie LIMIT 0"_s)) {
        LOG_ERROR("Failed to verify cookie database schema: %s", m_database.lastErrorMsg());
        return makeUnexpected(errorForSchemaResult(m_database.lastError()));
    }

    auto integrity = m_database.prepareStatement("PRAGMA quick_check;"_s);
    if (!integrity) {
        LOG_ERROR("Failed to execute database integrity check");
        return makeUnexpected(errorForSchemaResult(m_database.lastError()));
    }

    int resultCode = integrity->step();
    if (resultCode != SQLITE_ROW) {
        LOG_ERROR("Integrity quick_check step returned %d", resultCode);
        return makeUnexpected(errorForSQLiteResult(resultCode));
    }

    int columns = integrity->columnCount();
    if (columns != 1) {
        LOG_ERROR("Received %i columns performing integrity check, should be 1", columns);
        return makeUnexpected(DatabaseError::Corrupt);
    }

    String resultText = integrity->columnText(0);

    if (resultText != "ok"_s) {
        LOG_ERROR("Cookie database integrity check failed - %s", makeUTF8CString(resultText));
        return makeUnexpected(DatabaseError::Corrupt);
    }

    return { };
}

void CookieJarDB::deleteAllDatabaseFiles()
{
    closeDatabase();
    m_detectedDatabaseCorruption = false;
    if (isOnMemory())
        return;

    FileSystem::deleteFile(m_databasePath);
    FileSystem::deleteFile(getCorruptionMarkerPath());
    FileSystem::deleteFile(makeString(m_databasePath, "-shm"_s));
    FileSystem::deleteFile(makeString(m_databasePath, "-wal"_s));
}

bool CookieJarDB::isEnabled() const
{
    if (m_databasePath.isEmpty())
        return false;

    return (m_acceptPolicy == CookieAcceptPolicy::Always || m_acceptPolicy == CookieAcceptPolicy::OnlyFromMainDocumentDomain || m_acceptPolicy == CookieAcceptPolicy::ExclusivelyFromMainDocumentDomain);
}

bool CookieJarDB::checkCookieAcceptPolicy(const URL& firstParty, const URL& url)
{
    if (m_acceptPolicy == CookieAcceptPolicy::Always)
        return true;

    // See https://bugs.webkit.org/show_bug.cgi?id=193458#c0
    if (m_acceptPolicy != CookieAcceptPolicy::OnlyFromMainDocumentDomain && m_acceptPolicy != CookieAcceptPolicy::ExclusivelyFromMainDocumentDomain)
        return false;

    if (firstParty.host() == url.host())
        return true;

    if (RegistrableDomain(firstParty).matches(url))
        return true;

    // third-party resources can read or write cookies if they have pre-existing cookies.
    if (m_acceptPolicy == CookieAcceptPolicy::OnlyFromMainDocumentDomain && hasCookies(url))
        return true;

    return false;
}

bool CookieJarDB::hasCookies(const URL& url)
{
    String host = url.host().convertToASCIILowercase();
    if (host.isEmpty())
        return false;

    if (PublicSuffixStore::singleton().isPublicSuffix(host))
        return false;

    RegistrableDomain registrableDomain { url };
    auto& statement = preparedStatement(CHECK_EXISTS_COOKIE_SQL);

    if (CookieUtil::isIPAddress(host) || !host.contains('.') || registrableDomain.isEmpty()) {
        statement.bindText(1, host);
        statement.bindNull(2);
    } else {
        statement.bindText(1, registrableDomain.string());
        statement.bindText(2, makeString("*."_s, registrableDomain.string()));
    }

    return statement.step() == SQLITE_ROW;
}

// The domains a cookie matching the host can be stored under (see
// SEARCH_COOKIES_BY_DOMAIN_SQL): the host, and "." + the host or each of its
// parents down to the registrable domain, the range '*.' + registrable domain
// covers. An IP address or a host without a registrable domain only matches
// itself.
static Vector<String, SEARCH_COOKIE_DOMAIN_SLOTS> cookieDomainsForHost(const String& host, const RegistrableDomain& registrableDomain)
{
    Vector<String, SEARCH_COOKIE_DOMAIN_SLOTS> domains { host };
    if (CookieUtil::isIPAddress(host) || !host.contains('.') || registrableDomain.isEmpty())
        return domains;
    const auto& registrable = registrableDomain.string();
    domains.append(makeString('.', host));
    size_t position = 0;
    while (host.length() - position > registrable.length()) {
        position = host.find('.', position);
        if (position == notFound || host.length() - position - 1 < registrable.length())
            break;
        ++position;
        domains.append(makeString('.', StringView(host).substring(position)));
    }
    return domains;
}

// Binds the domain slots (1 to SEARCH_COOKIE_DOMAIN_SLOTS); returns the next
// parameter index.
static int bindCookieDomains(SQLiteStatement& statement, std::span<const String> domains)
{
    int index = 1;
    for (; index <= SEARCH_COOKIE_DOMAIN_SLOTS; ++index) {
        if (static_cast<size_t>(index) <= domains.size())
            statement.bindText(index, domains[index - 1]);
        else
            statement.bindNull(index);
    }
    return index;
}

static std::optional<Cookie> cookieFromRow(SQLiteStatement&);

// The cookies a page on the host can read from script, whatever their path
// or partition, for the web process's cookie cache (WebCookieCache), which
// then answers document.cookie itself (#207).
Vector<Cookie> CookieJarDB::domCookiesForHost(const URL& url)
{
    Vector<Cookie> cookies;
    if (!isEnabled() || !m_database.isOpen())
        return cookies;
    String host = url.host().convertToASCIILowercase();
    if (host.isEmpty())
        return cookies;
    RegistrableDomain registrableDomain { url };
    auto domains = cookieDomainsForHost(host, registrableDomain);
    std::unique_ptr<SQLiteStatement> fallback;
    SQLiteStatement* statement;
    int index;
    if (domains.size() <= SEARCH_COOKIE_DOMAIN_SLOTS) {
        statement = &preparedStatement(DOM_COOKIES_BY_DOMAIN_SQL);
        index = bindCookieDomains(*statement, domains);
    } else {
        fallback = m_database.prepareStatement(SELECT_COOKIE_COLUMNS_SQL "WHERE ((domain = ?) OR (domain GLOB ?)) AND httponly = 0 "
            "AND (NOT ((session = 0) AND (expires <= ?))) ORDER BY length(path) DESC, created, rowid"_s);
        if (!fallback)
            return cookies;
        statement = fallback.get();
        statement->bindText(1, host);
        statement->bindText(2, makeString("*."_s, registrableDomain.string()));
        index = 3;
    }
    statement->bindInt64(index, WallTime::now().secondsSinceEpoch().milliseconds());
    while (statement->step() == SQLITE_ROW) {
        if (!CookieUtil::domainMatch(statement->columnText(2).convertToASCIILowercase(), host))
            continue;
        if (auto cookie = cookieFromRow(*statement))
            cookies.append(WTF::move(*cookie));
    }
    statement->reset();
    return cookies;
}

std::optional<Vector<Cookie>> CookieJarDB::searchCookies(const URL& firstParty, const SameSiteInfo& sameSiteInfo, const URL& requestUrl, const std::optional<bool>& httpOnly, const std::optional<bool>& secure, const std::optional<bool>& session)
{
    if (!isEnabled() || !m_database.isOpen())
        return std::nullopt;

    String requestHost = requestUrl.host().convertToASCIILowercase();
    if (requestHost.isEmpty())
        return std::nullopt;

    if (!checkCookieAcceptPolicy(firstParty, requestUrl))
        return std::nullopt;

    String requestPath = requestUrl.path().toString();
    if (requestPath.isEmpty())
        requestPath = "/"_s;

    RegistrableDomain registrableDomain { requestUrl };

    auto candidateDomains = cookieDomainsForHost(requestHost, registrableDomain);
    if (candidateDomains.size() <= SEARCH_COOKIE_DOMAIN_SLOTS) {
        auto& statement = preparedStatement(SEARCH_COOKIES_BY_DOMAIN_SQL);
        int index = bindCookieDomains(statement, candidateDomains);
        statement.bindInt64(index++, WallTime::now().secondsSinceEpoch().milliseconds());
        statement.bindInt(index++, httpOnly ? *httpOnly : -1);
        statement.bindInt(index++, secure ? *secure : -1);
        statement.bindInt(index++, session ? *session : -1);
        statement.bindText(index, firstParty.isValid() && firstParty.protocolIsInHTTPFamily() ? Site { firstParty }.toString() : emptyString());
        auto results = cookiesMatchingRequest(statement, sameSiteInfo, requestHost, requestPath);
        statement.reset();
        return results;
    }

    // A host with more labels than slots: search the whole registrable domain.
    auto pstmt = m_database.prepareStatement(SELECT_COOKIE_COLUMNS_SQL "WHERE "\
        "(NOT ((session = 0) AND (expires <= ?)))"
        "AND (httponly = COALESCE(NULLIF(?, -1), httponly)) "\
        "AND (secure = COALESCE(NULLIF(?, -1), secure)) "\
        "AND (session = COALESCE(NULLIF(?, -1), session)) "\
        "AND ((domain = ?) OR (domain GLOB ?)) "\
        "AND (partitionkey = '' OR partitionkey = ?) "\
        "ORDER BY length(path) DESC, created, rowid"_s);
    if (!pstmt)
        return std::nullopt;

    pstmt->bindInt64(1, WallTime::now().secondsSinceEpoch().milliseconds());
    pstmt->bindInt(2, httpOnly ? *httpOnly : -1);
    pstmt->bindInt(3, secure ? *secure : -1);
    pstmt->bindInt(4, session ? *session : -1);
    pstmt->bindText(5, requestHost);

    if (CookieUtil::isIPAddress(requestHost) || !requestHost.contains('.') || registrableDomain.isEmpty())
        pstmt->bindNull(6);
    else
        pstmt->bindText(6, makeString("*."_s, registrableDomain.string()));
    pstmt->bindText(7, firstParty.isValid() && firstParty.protocolIsInHTTPFamily() ? Site { firstParty }.toString() : emptyString());

    return cookiesMatchingRequest(*pstmt, sameSiteInfo, requestHost, requestPath);
}

Vector<Cookie> CookieJarDB::cookiesMatchingRequest(SQLiteStatement& statement, const SameSiteInfo& sameSiteInfo, const String& requestHost, const String& requestPath)
{
    auto* pstmt = &statement;
    Vector<Cookie> results;

    while (pstmt->step() == SQLITE_ROW) {

        String cookieName = pstmt->columnText(0);
        String cookieValue = pstmt->columnText(1);
        String cookieDomain = pstmt->columnText(2).convertToASCIILowercase();
        String cookiePath = pstmt->columnText(3);
        double cookieExpires = (double)pstmt->columnInt64(4);
        bool cookieHttpOnly = (pstmt->columnInt(5) == 1);
        bool cookieSecure = (pstmt->columnInt(6) == 1);
        bool cookieSession = (pstmt->columnInt(7) == 1);
        auto sameSite = pstmt->columnInt(9);
        auto cookieSameSite = sameSite >= 0 && sameSite <= static_cast<int>(Cookie::SameSitePolicy::Strict) ? static_cast<Cookie::SameSitePolicy>(sameSite) : Cookie::SameSitePolicy::None;

        if (!sameSiteInfo.isSameSite) {
            if (cookieSameSite == Cookie::SameSitePolicy::Strict)
                continue;
            if (cookieSameSite == Cookie::SameSitePolicy::Lax && (!sameSiteInfo.isTopSite || !sameSiteInfo.isSafeHTTPMethod))
                continue;
        }

        if (!CookieUtil::domainMatch(cookieDomain, requestHost))
            continue;

        // https://tools.ietf.org/html/rfc6265#section-5.1.4 "Paths and Path-Match"
        bool isPathMatched = cookiePath == requestPath
            || (requestPath.startsWith(cookiePath) && cookiePath.endsWith('/'))
            || (requestPath.startsWith(cookiePath) && (requestPath.codeUnitAt(cookiePath.length()) == '/'));

        if (!isPathMatched)
            continue;

        Cookie cookie;
        cookie.name = cookieName;
        cookie.value = cookieValue;
        cookie.domain = cookieDomain;
        cookie.path = cookiePath;
        if (cookieExpires)
            cookie.expires = cookieExpires;
        cookie.httpOnly = cookieHttpOnly;
        cookie.secure = cookieSecure;
        cookie.session = cookieSession;
        cookie.created = pstmt->columnDouble(8);
        cookie.sameSite = cookieSameSite;
        cookie.partitionKey = pstmt->columnText(10);
        results.append(WTF::move(cookie));
    }

    return results;
}

Vector<Cookie> CookieJarDB::getAllCookies()
{
    Vector<Cookie> result;
    if (!isEnabled() || !m_database.isOpen())
        return result;

    auto pstmt = m_database.prepareStatement(SELECT_COOKIE_COLUMNS_SQL "WHERE session = 1 OR expires > ? ORDER BY length(path) DESC, created, rowid"_s);
    if (!pstmt)
        return result;

    pstmt->bindInt64(1, WallTime::now().secondsSinceEpoch().milliseconds());
    while (pstmt->step() == SQLITE_ROW) {
        Cookie cookie;
        cookie.name = pstmt->columnText(0);
        cookie.value = pstmt->columnText(1);
        cookie.domain = pstmt->columnText(2).convertToASCIILowercase();
        cookie.path = pstmt->columnText(3);
        double cookieExpires = (double)pstmt->columnInt64(4);
        if (cookieExpires)
            cookie.expires = cookieExpires;
        cookie.httpOnly = (pstmt->columnInt(5) == 1);
        cookie.secure = (pstmt->columnInt(6) == 1);
        cookie.session = (pstmt->columnInt(7) == 1);
        cookie.created = pstmt->columnDouble(8);
        auto sameSite = pstmt->columnInt(9);
        if (sameSite >= 0 && sameSite <= static_cast<int>(Cookie::SameSitePolicy::Strict))
            cookie.sameSite = static_cast<Cookie::SameSitePolicy>(sameSite);
        cookie.partitionKey = pstmt->columnText(10);
        result.append(WTF::move(cookie));
    }
    return result;
}

bool CookieJarDB::hasHttpOnlyCookie(const Cookie& cookie)
{
    auto& statement = preparedStatement(CHECK_EXISTS_HTTPONLY_COOKIE_SQL);

    statement.bindText(1, cookie.name);
    statement.bindText(2, cookie.domain);
    statement.bindText(3, cookie.path);
    statement.bindText(4, cookie.partitionKey.isEmpty() ? emptyString() : cookie.partitionKey);

    return statement.step() == SQLITE_ROW;
}

static bool checkSecureCookie(const Cookie& cookie)
{
    if (cookie.name.startsWith("__Secure-"_s) && !cookie.secure)
        return false;

    // Cookies for __Host must have the Secure attribute, path explicitly set to "/", and no domain attribute
    if (cookie.name.startsWith("__Host-"_s) && (!cookie.secure || cookie.path != "/"_s || !cookie.domain.isEmpty()))
        return false;

    return true;
}

bool CookieJarDB::canAcceptCookie(const Cookie& cookie, const URL& firstParty, const URL& url, CookieJarDB::Source source)
{
    if (PublicSuffixStore::singleton().isPublicSuffix(cookie.domain))
        return false;

    bool fromJavaScript = source == CookieJarDB::Source::Script;
    if (fromJavaScript && (cookie.httpOnly || hasHttpOnlyCookie(cookie)))
        return false;

    if (!CookieUtil::domainMatch(cookie.domain, url.host().convertToASCIILowercase()))
        return false;

    if (!checkCookieAcceptPolicy(firstParty, url))
        return false;

    return true;
}

static std::optional<Cookie> cookieFromRow(SQLiteStatement& statement)
{
    Cookie cookie;
    cookie.name = statement.columnText(0);
    cookie.value = statement.columnText(1);
    cookie.domain = statement.columnText(2);
    cookie.path = statement.columnText(3);
    cookie.session = statement.columnInt(7) == 1;
    if (!cookie.session)
        cookie.expires = static_cast<double>(statement.columnInt64(4));
    cookie.httpOnly = statement.columnInt(5) == 1;
    cookie.secure = statement.columnInt(6) == 1;
    cookie.created = statement.columnDouble(8);
    auto sameSite = statement.columnInt(9);
    if (sameSite < 0 || sameSite > static_cast<int>(Cookie::SameSitePolicy::Strict))
        return std::nullopt;
    cookie.sameSite = static_cast<Cookie::SameSitePolicy>(sameSite);
    cookie.partitionKey = statement.columnText(10);
    return cookie;
}

static bool isExpired(const Cookie& cookie, double now)
{
    return !cookie.session && cookie.expires.value_or(0) <= now;
}

bool CookieJarDB::evictOldestCookies(const Cookie& kept, Vector<CookieChange>& changes)
{
    auto count = m_database.prepareStatement("SELECT COUNT(*) FROM Cookie WHERE domain = ?;"_s);
    if (!count || count->bindText(1, kept.domain) != SQLITE_OK || count->step() != SQLITE_ROW)
        return false;
    auto excess = count->columnInt(0) - maximumCookiesPerDomain;
    if (excess <= 0)
        return true;
    Vector<Cookie> evicted;
    {
        auto select = m_database.prepareStatement(SELECT_COOKIE_COLUMNS_SQL "WHERE domain = ? AND NOT (name = ? AND path = ? AND partitionkey = ?) ORDER BY created, rowid LIMIT ?;"_s);
        if (!select || select->bindText(1, kept.domain) != SQLITE_OK || select->bindText(2, kept.name) != SQLITE_OK
            || select->bindText(3, kept.path) != SQLITE_OK || select->bindText(4, kept.partitionKey.isEmpty() ? emptyString() : kept.partitionKey) != SQLITE_OK
            || select->bindInt(5, excess) != SQLITE_OK)
            return false;
        int code;
        while ((code = select->step()) == SQLITE_ROW) {
            auto cookie = cookieFromRow(*select);
            if (!cookie)
                return false;
            evicted.append(WTF::move(*cookie));
        }
        if (code != SQLITE_DONE)
            return false;
    }
    for (auto& cookie : evicted) {
        auto statement = m_database.prepareStatement(DELETE_COOKIE_BY_NAME_DOMAIN_PATH_SQL);
        if (!statement || statement->bindText(1, cookie.name) != SQLITE_OK || statement->bindText(2, cookie.domain) != SQLITE_OK
            || statement->bindText(3, cookie.path) != SQLITE_OK || statement->bindText(4, cookie.partitionKey.isEmpty() ? emptyString() : cookie.partitionKey) != SQLITE_OK
            || !checkSQLiteReturnCode(statement->step()))
            return false;
        changes.append({ WTF::move(cookie), true, CookieChangeCause::Evicted });
    }
    return true;
}

bool CookieJarDB::readCookie(const Cookie& key, std::optional<Cookie>& cookie)
{
    cookie = std::nullopt;
    auto statement = m_database.prepareStatement(SELECT_COOKIE_COLUMNS_SQL "WHERE name = ? AND domain = ? AND path = ? AND partitionkey = ?"_s);
    if (!statement || statement->bindText(1, key.name) != SQLITE_OK
        || statement->bindText(2, key.domain) != SQLITE_OK || statement->bindText(3, key.path) != SQLITE_OK
        || statement->bindText(4, key.partitionKey.isEmpty() ? emptyString() : key.partitionKey) != SQLITE_OK)
        return false;
    auto code = statement->step();
    if (code == SQLITE_DONE)
        return true;
    if (code != SQLITE_ROW) {
        checkSQLiteReturnCode(code);
        return false;
    }
    cookie = cookieFromRow(*statement);
    if (!cookie || statement->step() != SQLITE_DONE) {
        cookie = std::nullopt;
        return false;
    }
    return true;
}

void CookieJarDB::setCookieChangeHandler(RefPtr<ChangeHandler>&& handler)
{
    m_cookieChangeHandler = WTF::move(handler);
    if (!m_cookieChangeHandler) {
        m_cookieExpirationTimer = nullptr;
        return;
    }
    if (!m_cookieExpirationTimer) {
        m_cookieExpirationTimer = makeUnique<RunLoop::Timer>(Ref { RunLoop::currentSingleton() }, "CookieJarDB::expiration"_s, [this] {
            cookieExpirationTimerFired();
        });
    }
    scheduleCookieExpiration();
}

void CookieJarDB::scheduleCookieExpiration()
{
    if (!m_cookieExpirationTimer)
        return;
    if (!isEnabled() || !m_database.isOpen()) {
        m_cookieExpirationTimer->stop();
        return;
    }
    // MIN alone is answered from expires_index; it is NULL when there are no
    // persistent cookies (COUNT(*) here walked them all).
    auto statement = m_database.prepareStatement("SELECT MIN(expires) FROM Cookie WHERE session = 0"_s);
    if (!statement || statement->step() != SQLITE_ROW) {
        m_cookieExpirationTimer->startOneShot(1_s);
        return;
    }
    if (std::holds_alternative<std::nullptr_t>(statement->columnValue(0))) {
        m_cookieExpirationTimer->stop();
        return;
    }
    auto delay = Seconds::fromMilliseconds(statement->columnInt64(0) - WallTime::now().secondsSinceEpoch().milliseconds());
    // Recheck the wall clock at least once per minute while persistent cookies
    // exist. A clock adjustment must not postpone expiry for days.
    m_cookieExpirationTimer->startOneShot(std::clamp(delay, 1_ms, 60_s));
}

void CookieJarDB::cookieExpirationTimerFired()
{
    // A failed SQL deletion retries later. A successful sweep schedules the
    // next expiry before notifying observers, which may destroy this database.
    m_cookieExpirationTimer->startOneShot(1_s);
    deleteExpiredCookies();
}

void CookieJarDB::notifyCookieChanges(Vector<CookieChange>&& changes)
{
    // Keep the callback alive if it unregisters itself. All transactions and
    // statements have finished, and callers must not touch this database after
    // delivery: the callback may re-enter a mutation or destroy its owner.
    scheduleCookieExpiration();
    RefPtr handler = m_cookieChangeHandler;
    if (handler && !changes.isEmpty())
        handler->run(WTF::move(changes));
}

bool CookieJarDB::setCookie(const Cookie& cookie)
{
    std::optional<Cookie> storedCookie;
    return setCookieWithResult(cookie, storedCookie);
}

bool CookieJarDB::setCookieWithResult(const Cookie& cookie, std::optional<Cookie>& storedCookie)
{
    storedCookie = std::nullopt;
    if (!isEnabled() || !m_database.isOpen())
        return false;
    if (!cookie.partitionKey.isEmpty()) {
        URL partitionURL { cookie.partitionKey };
        if (!cookie.secure || !partitionURL.isValid() || !partitionURL.protocolIsInHTTPFamily()
            || partitionURL.host().isEmpty() || Site { partitionURL }.toString() != cookie.partitionKey)
            return false;
    }
    auto expires = cookie.expires.value_or(0.0);
    if (!std::isfinite(expires) || expires < static_cast<double>(std::numeric_limits<int64_t>::min())
        || expires >= static_cast<double>(std::numeric_limits<int64_t>::max()))
        return false;

    Vector<CookieChange> changes;
    std::optional<Cookie> result;
    {
        SQLiteTransaction transaction(m_database);
        transaction.begin();
        if (!transaction.inProgress())
            return false;
        std::optional<Cookie> previous;
        if (!readCookie(cookie, previous))
            return false;
        auto now = WallTime::now().secondsSinceEpoch().milliseconds();
        bool previousExpired = previous && isExpired(*previous, now);
        bool expiredReplacement = !cookie.session && expires <= now;
        if (previous && (previousExpired || expiredReplacement)) {
            auto statement = m_database.prepareStatement(DELETE_COOKIE_BY_NAME_DOMAIN_PATH_SQL);
            if (!statement || statement->bindText(1, cookie.name) != SQLITE_OK
                || statement->bindText(2, cookie.domain) != SQLITE_OK || statement->bindText(3, cookie.path) != SQLITE_OK
                || statement->bindText(4, cookie.partitionKey.isEmpty() ? emptyString() : cookie.partitionKey) != SQLITE_OK
                || !checkSQLiteReturnCode(statement->step()) || m_database.lastChanges() != 1)
                return false;
        }
        if (!expiredReplacement) {
            auto* statement = &preparedStatement(SET_COOKIE_SQL);
            // FIXME: Add an eviction policy before reporting eviction events.
            if (statement->bindText(1, cookie.name) != SQLITE_OK
                || statement->bindText(2, cookie.value) != SQLITE_OK || statement->bindText(3, cookie.domain) != SQLITE_OK
                || statement->bindText(4, cookie.path) != SQLITE_OK
                || statement->bindInt64(5, cookie.session ? 0 : static_cast<int64_t>(expires)) != SQLITE_OK
                || statement->bindInt(6, cookie.value.length()) != SQLITE_OK
                || statement->bindInt(7, cookie.session ? 1 : 0) != SQLITE_OK
                || statement->bindInt(8, cookie.httpOnly ? 1 : 0) != SQLITE_OK
                || statement->bindInt(9, cookie.secure ? 1 : 0) != SQLITE_OK
                || statement->bindDouble(10, std::isfinite(cookie.created) && cookie.created > 0 ? cookie.created : now) != SQLITE_OK
                || statement->bindInt(11, static_cast<int>(cookie.sameSite)) != SQLITE_OK
                || statement->bindText(12, cookie.partitionKey.isEmpty() ? emptyString() : cookie.partitionKey) != SQLITE_OK
                || !checkSQLiteReturnCode(statement->step()) || m_database.lastChanges() != 1)
                return false;
            if (!readCookie(cookie, result) || !result)
                return false;
            if (!previous && !evictOldestCookies(*result, changes))
                return false;
        }
        if (previous)
            changes.append({ WTF::move(*previous), true, previousExpired ? CookieChangeCause::Expired : expiredReplacement ? CookieChangeCause::ExpiredOverwrite : CookieChangeCause::Overwrite });
        if (result)
            changes.append({ *result, false, CookieChangeCause::Explicit });
        transaction.commit();
        if (transaction.inProgress())
            return false;
    }
    // Capture the receipt before callbacks can perform another write.
    storedCookie = WTF::move(result);
    notifyCookieChanges(WTF::move(changes));
    return true;
}

bool CookieJarDB::setCookie(const URL& firstParty, const URL& url, const String& body, CookieJarDB::Source source, std::optional<Seconds> cappedLifetime)
{
    if (!isEnabled() || !m_database.isOpen())
        return false;

    if (url.isEmpty() || body.isEmpty())
        return false;

    bool partitioned = false;
    auto cookie = CookieUtil::parseCookieHeader(body, &partitioned);
    if (!cookie || (cookie->name.isEmpty() && cookie->value.isEmpty()))
        return false;

    if (!checkSecureCookie(*cookie))
        return false;

    if (partitioned) {
        bool secureURL = url.protocolIs("https"_s);
#if PLATFORM(HAIKU) && USE(SUMMIT)
        // An onion service's http is a secure context (#331).
        secureURL = secureURL || (url.protocolIs("http"_s) && url.host().endsWithIgnoringASCIICase(".onion"_s));
#endif
        if (!cookie->secure || !secureURL || !firstParty.isValid()
            || !firstParty.protocolIsInHTTPFamily() || firstParty.host().isEmpty())
            return false;
        cookie->partitionKey = Site { firstParty }.toString();
        if (cookie->partitionKey.isEmpty())
            return false;
    }

    if (cookie->domain.isEmpty())
        cookie->domain = url.host().convertToASCIILowercase();

    if (cookie->path.isEmpty())
        cookie->path = CookieUtil::defaultPathForURL(url);

    if (!canAcceptCookie(*cookie, firstParty, url, source))
        return false;

    if (cappedLifetime && cookie->expires) {
        ASSERT(*cappedLifetime >= 0_s);
        auto cappedExpires = WallTime::now() + *cappedLifetime;
        if (cappedExpires < WallTime::fromRawSeconds(*cookie->expires / msPerSecond))
            cookie->expires = cappedExpires.secondsSinceEpoch().milliseconds();
    }

    return setCookie(*cookie);
}

HashSet<String> CookieJarDB::allDomains()
{
    auto statement = m_database.prepareStatement(SELECT_ALL_DOMAINS_SQL);
    if (!statement)
        return { };

    HashSet<String> domains;
    while (statement->step() == SQLITE_ROW) {
        auto domain = statement->columnText(0);
        domains.add(domain);
    }
    return domains;
}

bool CookieJarDB::deleteCookie(const Cookie& cookie)
{
    // An empty path is still an exact key for this API.
    return deleteCookiesMatching(SELECT_COOKIE_COLUMNS_SQL "WHERE name = ? AND domain = ? AND path = ? AND partitionkey = ? ORDER BY rowid"_s,
        DELETE_COOKIE_BY_NAME_DOMAIN_PATH_SQL, [&cookie](SQLiteStatement& statement) {
            return statement.bindText(1, cookie.name) == SQLITE_OK && statement.bindText(2, cookie.domain) == SQLITE_OK && statement.bindText(3, cookie.path) == SQLITE_OK
                && statement.bindText(4, cookie.partitionKey.isEmpty() ? emptyString() : cookie.partitionKey) == SQLITE_OK;
        }, CookieChangeCause::Explicit);
}

bool CookieJarDB::deleteCookie(const String& url, const String& name)
{
    if (!isEnabled() || !m_database.isOpen())
        return false;

    String urlCopied = String(url);
    if (urlCopied.startsWith('.'))
        urlCopied = urlCopied.substring(1);

    URL urlObj({ }, urlCopied);
    if (urlObj.isValid()) {
        String hostStr(urlObj.host().toString());
        String pathStr(urlObj.path().toString());
        return deleteCookieInternal(name, hostStr, pathStr);
    }

    return false;
}

bool CookieJarDB::deleteCookieInternal(const String& name, const String& domain, const String& path)
{
    return deleteCookiesMatching(path.isEmpty() ? SELECT_COOKIE_COLUMNS_SQL "WHERE name = ? AND domain = ? AND partitionkey = '' ORDER BY rowid"_s
        : SELECT_COOKIE_COLUMNS_SQL "WHERE name = ? AND domain = ? AND path = ? AND partitionkey = ? ORDER BY rowid"_s,
        path.isEmpty() ? DELETE_COOKIE_BY_NAME_DOMAIN_SQL : DELETE_COOKIE_BY_NAME_DOMAIN_PATH_SQL,
        [&name, &domain, &path](SQLiteStatement& statement) {
            return statement.bindText(1, name) == SQLITE_OK && statement.bindText(2, domain) == SQLITE_OK
                && (path.isEmpty() || (statement.bindText(3, path) == SQLITE_OK && statement.bindText(4, emptyString()) == SQLITE_OK));
        }, CookieChangeCause::Explicit);
}

bool CookieJarDB::deleteCookiesMatching(ASCIILiteral selectSQL, ASCIILiteral deleteSQL, Function<bool(SQLiteStatement&)>&& bind, CookieChangeCause cause)
{
    if (!isEnabled() || !m_database.isOpen())
        return false;
    Vector<CookieChange> changes;
    {
        SQLiteTransaction transaction(m_database);
        transaction.begin();
        if (!transaction.inProgress())
            return false;
        auto now = WallTime::now().secondsSinceEpoch().milliseconds();
        {
            auto select = m_database.prepareStatement(selectSQL);
            if (!select || !bind(*select))
                return false;
            int code;
            while ((code = select->step()) == SQLITE_ROW) {
                auto cookie = cookieFromRow(*select);
                if (!cookie)
                    return false;
                auto removalCause = isExpired(*cookie, now) ? CookieChangeCause::Expired : cause;
                changes.append({ WTF::move(*cookie), true, removalCause });
            }
            if (code != SQLITE_DONE) {
                checkSQLiteReturnCode(code);
                return false;
            }
        }
        {
            auto statement = m_database.prepareStatement(deleteSQL);
            if (!statement || !bind(*statement) || !checkSQLiteReturnCode(statement->step())
                || static_cast<size_t>(m_database.lastChanges()) != changes.size())
                return false;
        }
        transaction.commit();
        if (transaction.inProgress())
            return false;
    }
    notifyCookieChanges(WTF::move(changes));
    return true;
}

bool CookieJarDB::deleteCookies(const String&)
{
    // NOT IMPLEMENTED
    // TODO: this function will be called if application calls WKCookieManagerDeleteCookiesForHostname() in WKCookieManager.h.
    return false;
}

bool CookieJarDB::deleteCookiesForHostname(const String& hostname, IncludeHttpOnlyCookies includeHttpOnlyCookies)
{
    return deleteCookiesMatching(includeHttpOnlyCookies == IncludeHttpOnlyCookies::Yes
        ? SELECT_COOKIE_COLUMNS_SQL "WHERE domain = ? ORDER BY rowid"_s
        : SELECT_COOKIE_COLUMNS_SQL "WHERE domain = ? AND httponly = 0 ORDER BY rowid"_s,
        includeHttpOnlyCookies == IncludeHttpOnlyCookies::Yes ? DELETE_COOKIES_BY_DOMAIN_SQL : DELETE_COOKIES_BY_DOMAIN_EXCEPT_HTTP_ONLY_SQL,
        [&hostname](SQLiteStatement& statement) { return statement.bindText(1, hostname) == SQLITE_OK; }, CookieChangeCause::Explicit);
}

bool CookieJarDB::deleteAllCookies()
{
    return deleteCookiesMatching(SELECT_COOKIE_COLUMNS_SQL "ORDER BY rowid"_s, DELETE_ALL_COOKIE_SQL,
        [](SQLiteStatement&) { return true; }, CookieChangeCause::Explicit);
}

bool CookieJarDB::deleteCookiesModifiedSince(WallTime since)
{
    // Clearing "all time" arrives as the epoch.
    if (since <= WallTime::fromRawSeconds(0))
        return deleteAllCookies();
    // created holds milliseconds; lastupdated is SQLite's CURRENT_TIMESTAMP text in UTC.
    auto milliseconds = since.secondsSinceEpoch().milliseconds();
    auto seconds = static_cast<int64_t>(since.secondsSinceEpoch().seconds());
    return deleteCookiesMatching(SELECT_COOKIE_COLUMNS_SQL "WHERE created >= ?1 OR lastupdated >= datetime(?2, 'unixepoch') ORDER BY rowid"_s,
        "DELETE FROM Cookie WHERE created >= ?1 OR lastupdated >= datetime(?2, 'unixepoch')"_s,
        [milliseconds, seconds](SQLiteStatement& statement) {
            return statement.bindDouble(1, milliseconds) == SQLITE_OK && statement.bindInt64(2, seconds) == SQLITE_OK;
        }, CookieChangeCause::Explicit);
}

bool CookieJarDB::deleteExpiredCookies()
{
    auto now = static_cast<int64_t>(WallTime::now().secondsSinceEpoch().milliseconds());
    return deleteCookiesMatching(SELECT_COOKIE_COLUMNS_SQL "WHERE session = 0 AND expires <= ? ORDER BY rowid"_s,
        "DELETE FROM Cookie WHERE session = 0 AND expires <= ?"_s,
        [now](SQLiteStatement& statement) { return statement.bindInt64(1, now) == SQLITE_OK; }, CookieChangeCause::Expired);
}

std::expected<void, CookieJarDB::DatabaseError> CookieJarDB::createPrepareStatement(ASCIILiteral sql)
{
    auto statement = m_database.prepareStatement(sql);
    if (!statement) {
        int error = m_database.lastError();
        checkSQLiteReturnCode(error);
        LOG_ERROR("Failed to prepare cookie database statement: %s", m_database.lastErrorMsg());
        return makeUnexpected(errorForSchemaResult(error));
    }
    m_statements.add(sql, WTF::move(statement));
    return { };
}

SQLiteStatement& CookieJarDB::preparedStatement(const String& sql)
{
    const auto& statement = m_statements.get(sql);
    ASSERT(statement);
    statement->reset();
    return *statement;
}

std::expected<void, CookieJarDB::DatabaseError> CookieJarDB::executeSQLStatement(std::unique_ptr<SQLiteStatement>&& statement)
{
    if (!statement) {
        int error = m_database.lastError();
        checkSQLiteReturnCode(error);
        LOG_ERROR("Failed to prepare sql statement with error: %s", m_database.lastErrorMsg());
        return makeUnexpected(errorForSchemaResult(error));
    }

    int ret = statement->step();
    if (!checkSQLiteReturnCode(ret)) {
        LOG_ERROR("Failed to execute SQL error: %s", m_database.lastErrorMsg());
        return makeUnexpected(errorForSchemaResult(ret));
    }

    return { };
}

} // namespace WebCore
