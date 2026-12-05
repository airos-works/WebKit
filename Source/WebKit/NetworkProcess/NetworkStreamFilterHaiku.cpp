/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#include "NetworkStreamFilterHaiku.h"

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "NetworkConnectionToWebProcess.h"
#include "NetworkProcess.h"
#include "NetworkProcessConnectionMessages.h"
#include "NetworkResourceLoader.h"
#include "SharedBufferReference.h"
#include <WebCore/SharedBuffer.h>
#include <WebCore/UserContentURLPattern.h>

namespace WebKit {
using namespace WebCore;

// Data delivered to a filter's ondata listeners and not yet acknowledged.
static constexpr uint64_t maximumBytesInFlight = 1024 * 1024;

WTF_MAKE_TZONE_ALLOCATED_IMPL(NetworkStreamFilterChainHaiku);

NetworkStreamFilterChainHaiku::NetworkStreamFilterChainHaiku(NetworkProcess& networkProcess, uint64_t resourceLoadIdentifier, Client&& client)
    : m_networkProcess(networkProcess)
    , m_resourceLoadIdentifier(resourceLoadIdentifier)
    , m_client(WTF::move(client))
{
}

NetworkStreamFilterChainHaiku::~NetworkStreamFilterChainHaiku()
{
    // The load went away (cancelled, or the page closed) while filters were
    // still working on it.
    for (auto& stage : m_stages) {
        m_networkProcess->unregisterStreamFilterHaiku(stage.process, stage.filterID);
        if (stage.state == State::Active && !stage.stopSent)
            sendEvent(stage, StreamFilterEventHaiku::Error, nullptr, "Channel redirected"_s);
    }
}

void NetworkStreamFilterChainHaiku::addFilter(ProcessIdentifier process, uint64_t filterID)
{
    m_stages.append(Stage { process, filterID });
    m_networkProcess->registerStreamFilterHaiku(process, filterID, m_resourceLoadIdentifier);
}

std::optional<size_t> NetworkStreamFilterChainHaiku::stageIndex(ProcessIdentifier process, uint64_t filterID) const
{
    for (size_t index = 0; index < m_stages.size(); ++index) {
        if (m_stages[index].process == process && m_stages[index].filterID == filterID)
            return index;
    }
    return std::nullopt;
}

void NetworkStreamFilterChainHaiku::sendEvent(const Stage& stage, StreamFilterEventHaiku event, const SharedBuffer* data, const String& error)
{
    RefPtr connection = m_networkProcess->webProcessConnection(stage.process);
    if (!connection)
        return;
    IPC::SharedBufferReference reference;
    if (data)
        reference = IPC::SharedBufferReference { Ref { const_cast<SharedBuffer&>(*data) } };
    connection->connection().send(Messages::NetworkProcessConnection::StreamFilterEventHaiku(stage.filterID, static_cast<uint8_t>(event), WTF::move(reference), error), 0);
}

void NetworkStreamFilterChainHaiku::receive(const FragmentedSharedBuffer& buffer)
{
    if (m_complete)
        return;
    push(0, buffer);
}

void NetworkStreamFilterChainHaiku::push(size_t index, const FragmentedSharedBuffer& buffer)
{
    if (m_complete || buffer.isEmpty())
        return;
    if (index == m_stages.size()) {
        m_client.deliver(buffer);
        return;
    }
    auto& stage = m_stages[index];
    switch (stage.state) {
    case State::Closed:
        return;
    case State::Disconnected:
        push(index + 1, buffer);
        return;
    case State::Active:
        stage.pending.append(buffer.makeContiguous());
        pump(index);
        return;
    }
}

void NetworkStreamFilterChainHaiku::pump(size_t index)
{
    auto& stage = m_stages[index];
    if (stage.state != State::Active || stage.suspended)
        return;
    while (!stage.pending.isEmpty() && stage.inFlight < maximumBytesInFlight) {
        auto chunk = stage.pending.takeFirst();
        if (!stage.started) {
            stage.started = true;
            sendEvent(stage, StreamFilterEventHaiku::Start);
        }
        stage.inFlight += chunk->size();
        sendEvent(stage, StreamFilterEventHaiku::Data, chunk.ptr());
    }
    // onstop once every byte of the response has been handled by ondata.
    if (stage.upstreamFinished && stage.pending.isEmpty() && !stage.inFlight && !stage.stopSent) {
        if (!stage.started) {
            stage.started = true;
            sendEvent(stage, StreamFilterEventHaiku::Start);
        }
        stage.stopSent = true;
        sendEvent(stage, StreamFilterEventHaiku::Stop);
    }
}

void NetworkStreamFilterChainHaiku::finishInput(size_t index)
{
    if (m_complete)
        return;
    if (index == m_stages.size()) {
        m_complete = true;
        m_client.finish();
        return;
    }
    auto& stage = m_stages[index];
    if (stage.upstreamFinished)
        return;
    stage.upstreamFinished = true;
    switch (stage.state) {
    case State::Closed:
        return;
    case State::Disconnected:
        finishInput(index + 1);
        return;
    case State::Active:
        pump(index);
        return;
    }
}

void NetworkStreamFilterChainHaiku::networkFinished()
{
    m_networkFinished = true;
    finishInput(0);
}

void NetworkStreamFilterChainHaiku::networkFailed(const String& error)
{
    m_networkFinished = true;
    m_complete = true;
    for (auto& stage : m_stages) {
        if (stage.state != State::Active)
            continue;
        sendEvent(stage, StreamFilterEventHaiku::Error, nullptr, error);
        stage.state = State::Disconnected;
        stage.pending.clear();
    }
}

void NetworkStreamFilterChainHaiku::close(size_t index)
{
    auto& stage = m_stages[index];
    // No effect after disconnect(), as in Firefox.
    if (stage.state != State::Active)
        return;
    stage.state = State::Closed;
    stage.pending.clear();
    stage.inFlight = 0;
    // What the filter wrote is the whole response: end it downstream now.
    finishInput(index + 1);
}

void NetworkStreamFilterChainHaiku::disconnect(size_t index)
{
    auto& stage = m_stages[index];
    if (stage.state != State::Active)
        return;
    stage.state = State::Disconnected;
    stage.inFlight = 0;
    // What the filter has not been given yet passes through unfiltered.
    auto pending = std::exchange(stage.pending, { });
    for (auto& chunk : pending)
        push(index + 1, chunk.get());
    if (stage.upstreamFinished) {
        stage.upstreamFinished = false;
        finishInput(index);
    }
}

void NetworkStreamFilterChainHaiku::write(ProcessIdentifier process, uint64_t filterID, Ref<SharedBuffer>&& data)
{
    auto index = stageIndex(process, filterID);
    // Firefox lets a filter write until it closes or disconnects (also after onstop).
    if (!index || m_stages[*index].state != State::Active)
        return;
    push(*index + 1, data.get());
}

void NetworkStreamFilterChainHaiku::command(ProcessIdentifier process, uint64_t filterID, StreamFilterCommandHaiku command)
{
    auto index = stageIndex(process, filterID);
    if (!index)
        return;
    auto& stage = m_stages[*index];
    switch (command) {
    case StreamFilterCommandHaiku::Close:
        close(*index);
        break;
    case StreamFilterCommandHaiku::Disconnect:
        disconnect(*index);
        break;
    case StreamFilterCommandHaiku::Suspend:
        stage.suspended = true;
        break;
    case StreamFilterCommandHaiku::Resume:
        stage.suspended = false;
        pump(*index);
        break;
    }
}

void NetworkStreamFilterChainHaiku::acknowledge(ProcessIdentifier process, uint64_t filterID, uint64_t bytes)
{
    auto index = stageIndex(process, filterID);
    if (!index)
        return;
    auto& stage = m_stages[*index];
    stage.inFlight -= std::min(stage.inFlight, bytes);
    pump(*index);
}

void NetworkStreamFilterChainHaiku::processDidClose(ProcessIdentifier process)
{
    for (size_t index = 0; index < m_stages.size(); ++index) {
        if (m_stages[index].process == process)
            disconnect(index);
    }
}

void NetworkProcess::setDeclarativeNetRequestOrderHaiku(Vector<std::pair<String, Vector<String>>>&& lists)
{
    m_declarativeNetRequestOrderHaiku.clear();
    m_declarativeNetRequestPatternsHaiku.clear();
    for (auto& [identifier, patterns] : lists) {
        m_declarativeNetRequestOrderHaiku.append(identifier);
        m_declarativeNetRequestPatternsHaiku.set(identifier, WTF::compactMap(patterns, [](auto& pattern) -> std::optional<WebCore::UserContentURLPattern> {
            WebCore::UserContentURLPattern parsed { pattern };
            if (parsed.isValid())
                return parsed;
            return std::nullopt;
        }));
    }
}

bool NetworkProcess::declarativeNetRequestAppliesHaiku(const String& identifier, const URL& url) const
{
    auto iterator = m_declarativeNetRequestPatternsHaiku.find(identifier);
    if (iterator == m_declarativeNetRequestPatternsHaiku.end())
        return false;
    for (auto& pattern : iterator->value) {
        if (pattern.matches(url))
            return true;
    }
    return false;
}

void NetworkProcess::registerWebExtensionLoadHaiku(uint64_t resourceLoadIdentifier, NetworkResourceLoader& loader)
{
    m_webExtensionLoadsHaiku.set(resourceLoadIdentifier, loader);
}

void NetworkProcess::unregisterWebExtensionLoadHaiku(uint64_t resourceLoadIdentifier)
{
    m_webExtensionLoadsHaiku.remove(resourceLoadIdentifier);
}

NetworkResourceLoader* NetworkProcess::webExtensionLoadHaiku(uint64_t resourceLoadIdentifier) const
{
    return m_webExtensionLoadsHaiku.get(resourceLoadIdentifier);
}

void NetworkProcess::attachStreamFilterHaiku(uint64_t resourceLoadIdentifier, ProcessIdentifier process, uint64_t filterIdentifier, CompletionHandler<void(bool)>&& completionHandler)
{
    // The UI process checked the extension's permissions for this request.
    RefPtr loader = webExtensionLoadHaiku(resourceLoadIdentifier);
    if (!loader || !filterIdentifier || m_streamFiltersHaiku.contains({ process, filterIdentifier }))
        return completionHandler(false);
    completionHandler(loader->attachStreamFilterHaiku(process, filterIdentifier));
}

void NetworkProcess::registerStreamFilterHaiku(ProcessIdentifier process, uint64_t filterIdentifier, uint64_t resourceLoadIdentifier)
{
    m_streamFiltersHaiku.set({ process, filterIdentifier }, resourceLoadIdentifier);
}

void NetworkProcess::unregisterStreamFilterHaiku(ProcessIdentifier process, uint64_t filterIdentifier)
{
    m_streamFiltersHaiku.remove({ process, filterIdentifier });
}

NetworkResourceLoader* NetworkProcess::streamFilterLoaderHaiku(ProcessIdentifier process, uint64_t filterIdentifier) const
{
    auto iterator = m_streamFiltersHaiku.find({ process, filterIdentifier });
    if (iterator == m_streamFiltersHaiku.end())
        return nullptr;
    RefPtr loader = webExtensionLoadHaiku(iterator->value);
    return loader && loader->streamFiltersHaiku() ? loader.get() : nullptr;
}

void NetworkProcess::webProcessConnectionDidCloseForStreamFiltersHaiku(ProcessIdentifier process)
{
    HashSet<uint64_t> loads;
    for (auto& [key, resourceLoadIdentifier] : m_streamFiltersHaiku) {
        if (key.first == process)
            loads.add(resourceLoadIdentifier);
    }
    for (auto resourceLoadIdentifier : loads) {
        RefPtr loader = webExtensionLoadHaiku(resourceLoadIdentifier);
        if (auto* chain = loader ? loader->streamFiltersHaiku() : nullptr)
            chain->processDidClose(process);
    }
}

} // namespace WebKit

#endif
