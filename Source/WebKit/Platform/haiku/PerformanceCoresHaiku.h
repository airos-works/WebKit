/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#pragma once

#include <OS.h>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <sys/types.h>
#include <vector>

namespace WebKit {

// Haiku's scheduler treats every core alike. Where an ARM SoC pairs fast and
// slow cores (the Cubie A7S's two Cortex-A76 and six A55, the RK3588's four
// A76 and four A55), the threads a page waits on then run on a slow core most
// of the time: on the Cubie scripts and layout took 2.2 times as long there.
// preferPerformanceCoresHaiku() keeps a thread on the fast cores. It does
// nothing where all cores are of one kind, on any CPU that is not ARM's own
// design, and with SUMMIT_PERFORMANCE_CORES=0.
class PerformanceCoresHaiku {
public:
    static void prefer(thread_id thread = find_thread(nullptr))
    {
        auto& cores = singleton();
        if (cores.m_setAffinity)
            cores.m_setAffinity(thread, sizeof(cores.m_mask), cores.m_mask);
    }

private:
    // As cpuset_t in Haiku's <gnu/sched.h> (CPU_SETSIZE 1024).
    uint32_t m_mask[1024 / 32] { };
    int (*m_setAffinity)(pid_t, size_t, const void*) { nullptr };

    static const PerformanceCoresHaiku& singleton()
    {
        static const PerformanceCoresHaiku cores;
        return cores;
    }

    // ARM's in-order "LITTLE" designs, by MIDR part number; the kernel gives
    // each core's MIDR as its model.
    static bool isEfficiencyCore(uint32_t midr)
    {
        if ((midr >> 24) != 0x41)
            return false;
        switch ((midr >> 4) & 0xfff) {
        case 0xd01: // Cortex-A32
        case 0xd02: // Cortex-A34
        case 0xd03: // Cortex-A53
        case 0xd04: // Cortex-A35
        case 0xd05: // Cortex-A55
        case 0xd46: // Cortex-A510
        case 0xd80: // Cortex-A520
            return true;
        default:
            return false;
        }
    }

    PerformanceCoresHaiku()
    {
#if defined(__aarch64__)
        const char* setting = std::getenv("SUMMIT_PERFORMANCE_CORES");
        if (setting && !std::strcmp(setting, "0"))
            return;
        uint32 count = 0;
        if (get_cpu_topology_info(nullptr, &count) != B_OK || !count)
            return;
        std::vector<cpu_topology_node_info> nodes(count);
        if (get_cpu_topology_info(nodes.data(), &count) != B_OK)
            return;
        // Depth first: each core node comes before the logical CPUs (SMT
        // nodes, numbered by CPU) that belong to it.
        uint32_t model = 0;
        unsigned fast = 0;
        unsigned slow = 0;
        for (uint32 i = 0; i < count; i++) {
            if (nodes[i].type == B_TOPOLOGY_CORE)
                model = nodes[i].data.core.model;
            else if (nodes[i].type == B_TOPOLOGY_SMT && nodes[i].id < 1024) {
                if (isEfficiencyCore(model))
                    slow++;
                else {
                    fast++;
                    m_mask[nodes[i].id / 32] |= 1u << (nodes[i].id % 32);
                }
            }
        }
        if (!fast || !slow)
            return;
        // libgnu's, looked up so that nothing changes where it is missing.
        m_setAffinity = reinterpret_cast<int (*)(pid_t, size_t, const void*)>(dlsym(RTLD_DEFAULT, "sched_setaffinity"));
#endif
    }
};

} // namespace WebKit
