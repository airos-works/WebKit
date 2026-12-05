/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */

#include "config.h"
#include "PermissionsPolicyViolationReportBody.h"

#include <wtf/NeverDestroyed.h>
#include <wtf/TZoneMallocInlines.h>

namespace WebCore {

WTF_MAKE_TZONE_ALLOCATED_IMPL(PermissionsPolicyViolationReportBody);

PermissionsPolicyViolationReportBody::PermissionsPolicyViolationReportBody(String&& featureId, String&& sourceFile, std::optional<int> lineNumber, std::optional<int> columnNumber, String&& disposition, String&& message)
    : m_featureId(WTF::move(featureId))
    , m_sourceFile(WTF::move(sourceFile))
    , m_lineNumber(lineNumber)
    , m_columnNumber(columnNumber)
    , m_disposition(WTF::move(disposition))
    , m_message(WTF::move(message))
{
}

Ref<PermissionsPolicyViolationReportBody> PermissionsPolicyViolationReportBody::create(String&& featureId, String&& sourceFile, std::optional<int> lineNumber, std::optional<int> columnNumber, String&& disposition, String&& message)
{
    return adoptRef(*new PermissionsPolicyViolationReportBody(WTF::move(featureId), WTF::move(sourceFile), lineNumber, columnNumber, WTF::move(disposition), WTF::move(message)));
}

const String& PermissionsPolicyViolationReportBody::type() const
{
    static NeverDestroyed<const String> reportType(MAKE_STATIC_STRING_IMPL("permissions-policy-violation"));
    return reportType;
}

} // namespace WebCore
