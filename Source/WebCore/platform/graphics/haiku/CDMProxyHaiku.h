// Copyright (C) 2026 Summit contributors. BSD-2-Clause.
#pragma once
#if ENABLE(ENCRYPTED_MEDIA)
#include "CDMProxy.h"
#include <array>

namespace WebCore {
class CDMProxyHaiku final : public CDMProxy {
public:
    static Ref<CDMProxyHaiku> create() { return adoptRef(*new CDMProxyHaiku); }
    std::optional<std::array<uint8_t, 16>> key(const std::array<uint8_t, 16>&) const;
};
} // namespace WebCore
#endif
