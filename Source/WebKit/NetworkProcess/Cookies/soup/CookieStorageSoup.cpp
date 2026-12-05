/*
 *  Copyright (C) 2021 Igalia S.L.
 *
 *  This library is free software; you can redistribute it and/or
 *  modify it under the terms of the GNU Lesser General Public
 *  License as published by the Free Software Foundation; either
 *  version 2 of the License, or (at your option) any later version.
 *
 *  This library is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 *  Lesser General Public License for more details.
 *
 *  You should have received a copy of the GNU Lesser General Public
 *  License along with this library; if not, write to the Free Software
 *  Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
 */

#include "config.h"
#include "CookieStorage.h"

#if USE(SOUP)
#include "NetworkStorageSession.h"

namespace WebKit {

void startObservingCookieChanges(NetworkStorageSession& storageSession, Function<void()>&& callback)
{
    storageSession.setCookieObserverHandler(WTF::move(callback));
}

#if USE(SUMMIT_COOKIE_CHANGES)
void startObservingCookieChangesWithDetails(NetworkStorageSession& storageSession, Function<void(Vector<WebCore::CookieChange>&&)>&& callback)
{
    storageSession.setCookieChangesHandler(WTF::move(callback));
}
#endif

void stopObservingCookieChanges(NetworkStorageSession& storageSession)
{
    storageSession.setCookieObserverHandler(nullptr);
#if USE(SUMMIT_COOKIE_CHANGES)
    storageSession.setCookieChangesHandler(nullptr);
#endif
}

} // namespace WebKit

#endif // USE(SOUP)
