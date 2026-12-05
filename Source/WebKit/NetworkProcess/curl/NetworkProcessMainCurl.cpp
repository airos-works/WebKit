/*
 * Copyright (C) 2020 Sony Interactive Entertainment Inc.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS ``AS IS''
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO,
 * THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL APPLE INC. OR ITS CONTRIBUTORS
 * BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF
 * THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "config.h"
#include "NetworkProcessMain.h"

#include "AuxiliaryProcessMain.h"
#include "NetworkProcess.h"
#include "NetworkSession.h"
#if PLATFORM(HAIKU)
#include "ProcessDiagnosticsHaiku.h"
#include <WebCore/CurlContext.h>
#include <WebCore/CurlRequestScheduler.h>
#include <wtf/WTFProcess.h>
#endif

namespace WebKit {

class NetworkProcessMainCurl final: public AuxiliaryProcessMainBase<NetworkProcess> {
public:
#if PLATFORM(HAIKU)
    bool platformInitialize() override
    {
        // The browser's debugging tools ask this process about its transfers
        // (ProcessDiagnosticsHaiku.h); the scheduler's workers are read
        // under their own locks, so the answer needs no main thread.
        ProcessDiagnosticsHaiku::addTopic("network", false, [] {
            auto report = JSON::Object::create();
            auto workers = JSON::Array::create();
            unsigned active = 0, queued = 0;
            for (auto& state : WebCore::CurlContext::singleton().scheduler().workerStatesHaiku()) {
                auto worker = JSON::Object::create();
                worker->setInteger("activeTransfers"_s, state.activeTransfers);
                worker->setInteger("queuedTasks"_s, state.queuedTasks);
                worker->setBoolean("running"_s, state.running);
                active += state.activeTransfers;
                queued += state.queuedTasks;
                workers->pushObject(WTF::move(worker));
            }
            report->setInteger("activeTransfers"_s, active);
            report->setInteger("queuedTasks"_s, queued);
            report->setArray("workers"_s, WTF::move(workers));
            return report;
        });
        ProcessDiagnosticsHaiku::start("network");
        return true;
    }
#endif
    void platformFinalize() override
    {
        Vector<PAL::SessionID> sessionIDs;
        NetworkProcess::singleton().forEachNetworkSession([&sessionIDs](auto& session) {
            sessionIDs.append(session.sessionID());
        });
        for (auto& sessionID : sessionIDs)
            NetworkProcess::singleton().destroySession(sessionID);
    }
};

int NetworkProcessMain(int argc, char** argv)
{
#if PLATFORM(HAIKU)
    // Finish the normal event loop and session teardown before exiting. Haiku's
    // exit() destroys libbe's global BMessage cache while process-lifetime WTF
    // work queues can still be dispatching messages on other threads.
    exitProcess(AuxiliaryProcessMain<NetworkProcessMainCurl>(argc, argv));
#else
    return AuxiliaryProcessMain<NetworkProcessMainCurl>(argc, argv);
#endif
}

} // namespace WebKit
