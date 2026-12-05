/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */

#pragma once

#include <WebCore/ReportBody.h>
#include <WebCore/ViolationReportType.h>
#include <wtf/TZoneMalloc.h>
#include <wtf/text/WTFString.h>

namespace WebCore {

// The body of a "permissions-policy-violation" report, as ReportingObserver
// sees it (https://w3c.github.io/webappsec-permissions-policy/#reporting).
class PermissionsPolicyViolationReportBody final : public ReportBody {
    WTF_MAKE_TZONE_ALLOCATED(PermissionsPolicyViolationReportBody);
public:
    static Ref<PermissionsPolicyViolationReportBody> create(String&& featureId, String&& sourceFile, std::optional<int> lineNumber, std::optional<int> columnNumber, String&& disposition, String&& message);

    const String& type() const LIFETIME_BOUND final;
    const String& featureId() const LIFETIME_BOUND { return m_featureId; }
    const String& sourceFile() const LIFETIME_BOUND { return m_sourceFile; }
    std::optional<int> lineNumber() const { return m_lineNumber; }
    std::optional<int> columnNumber() const { return m_columnNumber; }
    const String& disposition() const LIFETIME_BOUND { return m_disposition; }
    const String& message() const LIFETIME_BOUND { return m_message; }

private:
    PermissionsPolicyViolationReportBody(String&& featureId, String&& sourceFile, std::optional<int> lineNumber, std::optional<int> columnNumber, String&& disposition, String&& message);

    // No other report body uses StandardReportingAPIViolation, so it can tell
    // this body apart without a new ViolationReportType (which is also an IPC
    // enum) value.
    ViolationReportType reportBodyType() const final { return ViolationReportType::StandardReportingAPIViolation; }

    const String m_featureId;
    const String m_sourceFile;
    const std::optional<int> m_lineNumber;
    const std::optional<int> m_columnNumber;
    const String m_disposition;
    const String m_message;
};

} // namespace WebCore

SPECIALIZE_TYPE_TRAITS_BEGIN(WebCore::PermissionsPolicyViolationReportBody)
    static bool isType(const WebCore::ReportBody& reportBody) { return reportBody.reportBodyType() == WebCore::ViolationReportType::StandardReportingAPIViolation; }
SPECIALIZE_TYPE_TRAITS_END()
