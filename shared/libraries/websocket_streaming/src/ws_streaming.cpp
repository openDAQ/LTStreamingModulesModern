/*
 * Copyright 2022-2025 openDAQ d.o.o.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include <algorithm>
#include <cstring>
#include <functional>
#include <iterator>
#include <memory>
#include <string>
#include <utility>

#include <boost/algorithm/string/replace.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/post.hpp>
#include <boost/endian/conversion.hpp>
#include <boost/system/error_code.hpp>

#include <opendaq/opendaq.h>
#include <opendaq/streaming_impl.h>

#include <ws-streaming/connection.hpp>
#include <ws-streaming/remote_signal.hpp>
#include <ws-streaming/rule_types.hpp>
#include "websocket_streaming/constants.h"

#include <websocket_streaming/common.h>
#include <websocket_streaming/metadata_to_descriptor.h>
#include <websocket_streaming/ws_streaming.h>

#if DAQMODULES_LT_STREAMING_ENABLE_TLS
#include <boost/asio/ssl/error.hpp>
#endif

using namespace std::placeholders;

BEGIN_NAMESPACE_OPENDAQ_WEBSOCKET_STREAMING

#if DAQMODULES_LT_STREAMING_ENABLE_TLS

namespace
{
bool isTlsRejection(bool isSecureChannel, const boost::system::error_code& ec)
{
    if (!isSecureChannel)
        return false;

    return ec == boost::asio::error::connection_aborted
        || ec == boost::asio::error::connection_reset
        || ec == boost::asio::error::broken_pipe
        || ec == boost::asio::error::eof
        || ec == boost::asio::ssl::error::stream_truncated;
}

}

#endif

StreamingTypePtr WsStreaming::createType()
{
    return StreamingTypeBuilder()
        .setId(CONST_LT_STREAMING_ID)
        .setName("openDAQ WebSocket Streaming")
        .setDescription("Streaming from devices using the WebSocket Streaming Protocol")
        .setDefaultConfig(createDefaultConfig())
        .setConnectionStringPrefix(CONST_LT_STREAMING_PREFIX)
        .build();
}

#if DAQMODULES_LT_STREAMING_ENABLE_TLS

StreamingTypePtr WsStreaming::createSecureType()
{
    return StreamingTypeBuilder()
    .setId(CONST_LTS_STREAMING_ID)
        .setName("openDAQ WebSocket Streaming")
        .setDescription("Streaming from devices using the WebSocket Streaming Protocol and TLS encryption")
        .setDefaultConfig(createDefaultSecureConfig())
        .setConnectionStringPrefix(CONST_LTS_STREAMING_PREFIX)
        .build();
}

#endif

WsStreaming::WsStreaming(
        const StringPtr& connectionString,
        const ContextPtr& context,
        const PropertyObjectPtr& config)
    : Streaming(connectionString, context, true)
    , ioContext{1}
    , wsClient(ioContext.get_executor())
{
    // NOTE! The 'port' property is not used there. The formed 'connectionString'
    // must contain the port number.

    // The ws-streaming library wants a URL like ws://1.2.3.4:7418/foo.
    // So we simply need to replace the daq.lt:// prefix with ws://
    // and daq.lts:// with wss:// for secure channel
    wsConnectionString = connectionString.toStdString();
    boost::replace_all(wsConnectionString, "daq.lt://", "ws://");
    boost::replace_all(wsConnectionString, "daq.ws://", "ws://");
    boost::replace_all(wsConnectionString, "daq.lts://", "wss://");
    boost::replace_all(wsConnectionString, "daq.wss://", "wss://");
    isSecureChannel = wsConnectionString.find("wss://") != std::string::npos;

#if !DAQMODULES_LT_STREAMING_ENABLE_TLS
    if (isSecureChannel)
    {
        DAQ_THROW_EXCEPTION(InvalidParameterException,
            "Cannot connect to {}: this module was built without TLS support",
            connectionString.toStdString());
    }

#endif

    const auto effectiveConfig = populateConfigFromDefault(config, isSecureChannel);

#if DAQMODULES_LT_STREAMING_ENABLE_TLS

    if (isSecureChannel)
    {
        LOG_I("Secure channel requested, enabling TLS");

        if (effectiveConfig.getPropertyValue(PROPERTY_VERIFY_SERVER_CERT_CLIENT).asPtr<IBoolean>() == False)
        {
            LOG_W("Server certificate verification is disabled: the connection is encrypted, but the server "
                  "is not authenticated. Your connection is vulnerable to man-in-the-middle attacks.");

            try
            {
                wsClient.enable_tls_without_verification();
            }
            catch (const std::exception& e)
            {
                DAQ_THROW_EXCEPTION(InvalidParameterException, "Cannot enable TLS: {}", e.what());
            }
        }
        else
        {
            std::string certFilePath;
            std::string keyFilePath;
            std::string caCertFilePath;
            if (effectiveConfig.getPropertyValue(PROPERTY_ENABLE_MTLS_CLIENT).asPtr<IBoolean>() == True)
            {
                certFilePath = effectiveConfig.getPropertyValue(PROPERTY_WSS_CERT_FILE_PATH_CLIENT).asPtr<IString>().toStdString();
                keyFilePath = effectiveConfig.getPropertyValue(PROPERTY_WSS_KEY_FILE_PATH_CLIENT).asPtr<IString>().toStdString();

                if (certFilePath.empty() || keyFilePath.empty())
                    DAQ_THROW_EXCEPTION(InvalidParameterException, "TLS certificate or key file path is not configured");

                LOG_I("mTLS enabled, using cert file: \'{}\' and key file: \'{}\'", certFilePath, keyFilePath);
            }
            else
            {
                LOG_I("mTLS disabled");
            }

            caCertFilePath = effectiveConfig.getPropertyValue(PROPERTY_WSS_CA_CERT_FILE_PATH_CLIENT).asPtr<IString>().toStdString();
            if (caCertFilePath.empty())
                DAQ_THROW_EXCEPTION(InvalidParameterException, "TLS CA certificate file path is not configured");

            LOG_I("Using CA certificate file: \'{}\'", caCertFilePath);
            LOG_I("Trying to load TLS secrets...");

            try
            {
                wsClient.enable_tls(caCertFilePath, certFilePath, keyFilePath);
            }
            catch (const std::exception& e)
            {
                DAQ_THROW_EXCEPTION(InvalidParameterException, "Cannot load the TLS secrets: {}", e.what());
            }
        }
    }

#endif
}

void WsStreaming::connect()
{
    // Start the ws-streaming connection attempt.
    LOG_I("Connecting to {}", wsConnectionString);
    wsClient.async_connect(wsConnectionString,
        std::bind(&WsStreaming::onConnected, this, _1, _2));

    // Start a background thread to pump the Boost.Asio I/O context. The run() function returns
    // when there is no more work: on the failed-connection path below via ioContext.stop(), and
    // during normal teardown once the destructor closes the connection and the work drains.
    thread = std::thread{[this] { ioContext.run(); }};

    // Wait here until the connection is either established or failed.
    auto ec = promise.get_future().get();

    if (ec)
    {
        ioContext.stop();
        thread.join();

#if DAQMODULES_LT_STREAMING_ENABLE_TLS

        // A failure raised by the TLS layer means the peer was reached but not trusted.
        // That is an authentication problem.
        if (ec.category() == boost::asio::error::get_ssl_category())
        {
            DAQ_THROW_EXCEPTION(AuthenticationFailedException,
                "TLS handshake with {} failed: {}. Check the server certificate and the configured "
                "CA certificate, and the client certificate if mutual TLS is enabled",
                connectionString.toStdString(), ec.message());
        }

        if (isTlsRejection(isSecureChannel, ec))
        {
            DAQ_THROW_EXCEPTION(AuthenticationFailedException,
                "Failed to connect to {}: the peer closed the TLS connection during or right after "
                "the handshake ({}). This usually means the server rejected the client certificate",
                connectionString.toStdString(), ec.message());
        }

#endif

        DAQ_THROW_EXCEPTION(NotFoundException,
            "Failed to connect to {}: {}", connectionString.toStdString(), ec.message());
    }
}

void WsStreaming::disconnect()
{
    // connect() was not called, or it failed and has already stopped the thread
    if (!thread.joinable())
        return;

    LOG_I("Closing streaming connection and stopping Boost.Asio I/O context thread");

    // Tear the connection down on the I/O context's thread. The ws-streaming peer is not thread-safe,
    // and the connections below and the 'signals' map are only ever touched from that thread, so all
    // of this must run there rather than directly from the destructor.

    // Note we deliberately do NOT call ioContext.stop(): stopping abandons in-flight operations
    // instead of completing them, which corrupts the ssl::stream as it is destroyed
    boost::asio::post(ioContext, [this]
    {
        onAvailableConnection.disconnect();
        onUnavailableConnection.disconnect();

        for (auto& [id, entry] : signals)
        {
            entry->onSubscribed.disconnect();
            entry->onMetadataChanged.disconnect();
            entry->onDataReceived.disconnect();
            entry->onUnsubscribed.disconnect();
        }

        if (wsConnection)
            wsConnection->close();
    });

    thread.join();
}

WsStreaming::~WsStreaming()
{
    disconnect();
}

PropertyObjectPtr WsStreaming::populateConfigFromDefault(const PropertyObjectPtr& config, bool secure)
{
#if DAQMODULES_LT_STREAMING_ENABLE_TLS
    const auto defaultConfig = secure ? createDefaultSecureConfig() : createDefaultConfig();
#else
    (void) secure;
    const auto defaultConfig = createDefaultConfig();
#endif

    if (!config.assigned())
        return defaultConfig;

    for (const auto& prop : defaultConfig.getAllProperties())
    {
        if (config.hasProperty(prop.getName()))
            continue;

        config.addProperty(prop.asPtr<IPropertyInternal>(true).clone());
        config.setPropertyValue(prop.getName(), prop.getValue());
    }

    return config;
}

PropertyObjectPtr WsStreaming::createDefaultConfig()
{
    auto obj = PropertyObject();
    obj.addProperty(IntProperty(PROPERTY_WS_STREAMING_PORT_CLIENT, DEFAULT_WS_STREAMING_PORT));
    return obj;
}

#if DAQMODULES_LT_STREAMING_ENABLE_TLS

PropertyObjectPtr WsStreaming::createDefaultSecureConfig()
{
    constexpr Int minPortValue = 0;
    constexpr Int maxPortValue = 65535;

    auto defaultConfig = PropertyObject();

    {
        auto builder = IntPropertyBuilder(PROPERTY_WSS_STREAMING_PORT_CLIENT, DEFAULT_WSS_STREAMING_PORT)
                           .setMinValue(minPortValue)
                           .setMaxValue(maxPortValue);
        defaultConfig.addProperty(builder.build());
    }

    {
        auto builder = BoolPropertyBuilder(PROPERTY_VERIFY_SERVER_CERT_CLIENT, DEFAULT_VERIFY_SERVER_CERT);
        defaultConfig.addProperty(builder.build());
    }

    const auto verifyingServer = std::string("$") + PROPERTY_VERIFY_SERVER_CERT_CLIENT + " == 1";
    const auto verifyingServerWithMtls =
        "(" + verifyingServer + ") && ($" + PROPERTY_ENABLE_MTLS_CLIENT + " == 1)";

    {
        auto builder = BoolPropertyBuilder(PROPERTY_ENABLE_MTLS_CLIENT, DEFAULT_ENABLE_MTLS)
                           .setVisible(EvalValue(verifyingServer));
        defaultConfig.addProperty(builder.build());
    }

    {
        auto builder = StringPropertyBuilder(PROPERTY_WSS_CERT_FILE_PATH_CLIENT, DEFAULT_WSS_CERT_FILE_PATH)
                           .setVisible(EvalValue(verifyingServerWithMtls));
        defaultConfig.addProperty(builder.build());
    }

    {
        auto builder = StringPropertyBuilder(PROPERTY_WSS_KEY_FILE_PATH_CLIENT, DEFAULT_WSS_KEY_FILE_PATH)
                           .setVisible(EvalValue(verifyingServerWithMtls));
        defaultConfig.addProperty(builder.build());
    }

    {
        auto builder = StringPropertyBuilder(PROPERTY_WSS_CA_CERT_FILE_PATH_CLIENT, DEFAULT_WSS_CA_CERT_FILE_PATH)
                           .setVisible(EvalValue(verifyingServer));
        defaultConfig.addProperty(builder.build());
    }

    return defaultConfig;
}

#endif

void WsStreaming::onSetActive(bool active)
{
}

void WsStreaming::onAddSignal(const MirroredSignalConfigPtr& signal)
{
}

void WsStreaming::onRemoveSignal(const MirroredSignalConfigPtr& signal)
{
}

void WsStreaming::onSubscribeSignal(const StringPtr& signalId)
{
    // called on any thread; the signals map may only be touched on the I/O thread (see requestStrand)
    boost::asio::post(requestStrand,
        [this, id = signalId.toStdString()] { subscribeRemoteSignal(id); });
}

void WsStreaming::onUnsubscribeSignal(const StringPtr& signalId)
{
    // called on any thread; the signals map may only be touched on the I/O thread (see requestStrand)
    boost::asio::post(requestStrand,
        [this, id = signalId.toStdString()] { unsubscribeRemoteSignal(id); });
}

void WsStreaming::subscribeRemoteSignal(const std::string& signalId)
{
    LOG_I("Asked to subscribe signal {}", signalId);

    if (auto signalIt = signals.find(signalId); signalIt != signals.end())
    {
        // Don't subscribe a signal if we haven't actually registered it yet (because we're
        // waiting for its initial metadata). This should not happen.
        if (!signalIt->second->isPublished)
        {
            LOG_W("Found signal, but refusing to subscribe it because it's not published yet");
            return;
        }

        // Don't subscribe a signal if it's already subscribed.
        if (signalIt->second->isSubscribed)
        {
            LOG_I("Found signal, but refusing to subscribe it because it's already subscribed");
            return;
        }

        LOG_I("Found signal, subscribing");

        // a status signal has no stream of its own: the device sends it in the stream of the signal it belongs to
        const auto owner = signalIt->second->statusOf.lock();
        const auto& stream = owner ? owner : signalIt->second;
        const auto& other = owner ? owner : signalIt->second->statusEntry;
        signalIt->second->isSubscribed = true;
        signalIt->second->ackPending = true;

        // the other of the two signals has the stream open or on its way: this one is acked with it, or now
        if (other && other->isSubscribed)
        {
            signalIt->second->ackPending = other->ackPending;
            if (!other->ackPending)
                triggerSubscribeAck(signalId, true);
            return;
        }

        // A device can answer an unsubscribe before it has run it, and drops a subscribe that reaches it until then. While
        // the device reports the signal subscribed, the subscribe waits for the unsubscribe ack. A domain signal does not
        // wait: the device keeps it subscribed for its value signals, so no ack is on its way.
        stream->subscribeHeld = !stream->isDomain && stream->ptr->is_subscribed();
        if (!stream->subscribeHeld)
            stream->ptr->subscribe();
    }

    else
    {
        LOG_E("No such signal");
    }
}

void WsStreaming::unsubscribeRemoteSignal(const std::string& signalId)
{
    LOG_I("Asked to unsubscribe signal {}", signalId);

    if (auto signalIt = signals.find(signalId); signalIt != signals.end())
    {   
        // Don't unsubscribe a signal if it's not actually subscribed.
        if (!signalIt->second->isSubscribed)
        {
            LOG_W("Found signal, but refusing to unsubscribe it because it's not subscribed");
            return;
        }

        LOG_I("Found signal, unsubscribing");

        const auto owner = signalIt->second->statusOf.lock();
        const auto& stream = owner ? owner : signalIt->second;
        const auto& other = owner ? owner : signalIt->second->statusEntry;
        signalIt->second->isSubscribed = false;
        signalIt->second->ackPending = !other || !other->isSubscribed;

        // the stream stays open for the other of the two signals, so the device sends no ack
        if (!signalIt->second->ackPending)
        {
            triggerSubscribeAck(signalId, false);
            return;
        }

        // a held subscribe goes out first: the device gets every request, so an unsubscribe it never acks holds back one subscribe only
        if (std::exchange(stream->subscribeHeld, false))
            stream->ptr->subscribe();
        stream->ptr->unsubscribe();
    }

    else
    {
        LOG_E("No such signal");
    }
}

void WsStreaming::onConnected(
    const boost::system::error_code& ec,
    wss::connection_ptr connection)
{
    promise.set_value(ec);

    if (ec)
        return;

    LOG_I("Connected to remote peer");
    wsConnection = connection;

    onAvailableConnection = wsConnection->on_available.connect(
        std::bind(&WsStreaming::onRemoteSignalAvailable, this, _1));
    onUnavailableConnection = wsConnection->on_unavailable.connect(
        std::bind(&WsStreaming::onRemoteSignalUnavailable, this, _1));
}

std::shared_ptr<WsStreamingRemoteSignalEntry> WsStreaming::createSignalEntry(wss::remote_signal_ptr signal)
{
    // an entry may already exist if a signal discovered as a hidden domain is later advertised
    if (auto it = signals.find(signal->id()); it != signals.end())
        return it->second;

    auto entry = std::make_shared<WsStreamingRemoteSignalEntry>();
    entry->ptr = signal;

    std::weak_ptr<WsStreamingRemoteSignalEntry> weakEntry = entry;

    entry->onSubscribed         = signal->on_subscribed         .connect(std::bind(&WsStreaming::onRemoteSignalSubscribed,      this, weakEntry));
    entry->onMetadataChanged    = signal->on_metadata_changed   .connect(std::bind(&WsStreaming::onRemoteSignalMetadataChanged, this, weakEntry));
    entry->onDataReceived       = signal->on_data_received      .connect(std::bind(&WsStreaming::onRemoteSignalDataReceived,    this, weakEntry, _1, _2, _3, _4));
    entry->onUnsubscribed       = signal->on_unsubscribed       .connect(std::bind(&WsStreaming::onRemoteSignalUnsubscribed,    this, weakEntry));

    signals[signal->id()] = entry;

    return entry;
}

void WsStreaming::onRemoteSignalAvailable(wss::remote_signal_ptr signal)
{
    LOG_I("Signal available: {}", signal->id());

    auto entry = createSignalEntry(signal);

    // a reused entry (a hidden domain signal the device later advertises) needs no new fetch:
    // it is already published, has its metadata, or a fetch is already in flight
    if (entry->isPublished || entry->descriptor.assigned() || entry->fetching)
        return;

    // Do not immediately register the new signal with openDAQ. We need its metadata first so
    // we can make an openDAQ descriptor. Do an initial subscribe to get that metadata.
    entry->fetching = true;
    signal->subscribe();
}

void WsStreaming::onRemoteSignalSubscribed(std::weak_ptr<WsStreamingRemoteSignalEntry> weakEntry)
{
    auto entry = weakEntry.lock();
    if (!entry)
        return;

    LOG_I("Signal subscribed: {}", entry->ptr->id());

    // acks of the fetch do not reach openDAQ; after back-to-back requests, an earlier request's ack can answer the latest
    if (entry->isSubscribed && entry->ackPending)
    {
        entry->ackPending = false;
        triggerSubscribeAck(entry->ptr->id(), true);
    }

    // a status signal that joined a stream on its way waits for this ack: its own can come first (digiBOX) and is then past
    if (entry->statusEntry)
        onRemoteSignalSubscribed(entry->statusEntry);
}

void WsStreaming::onRemoteSignalMetadataChanged(std::weak_ptr<WsStreamingRemoteSignalEntry> weakEntry)
{
    auto entry = weakEntry.lock();
    if (!entry)
        return;

    LOG_I("Signal metadata changed: {}", entry->ptr->id());

    try
    {
        entry->lastPacket = nullptr;
        entry->descriptor = metadataToDescriptor(entry->ptr->metadata());
        if (!entry->statusValues.empty() && entry->statusValues.begin()->second.size() != entry->descriptor.getSampleSize())
            entry->statusValues.clear();
        entry->domainEntry = resolveDomainEntry(entry);

        if (entry->domainEntry)
        {
            entry->domainEntry->isDomain = true;
            LOG_D("Signal {} domain now points to {}", entry->ptr->id(), entry->domainEntry->ptr->id());
        }
        else
        {
            LOG_D("Signal {} domain now points to nullptr", entry->ptr->id());
        }

        // a device does not advertise a status signal: it names it in the signal it belongs to, and streams it with that signal
        if (const auto& json = entry->ptr->metadata().json(); wsConnection && json.contains("relatedSignals"))
            for (const auto& related : json["relatedSignals"])
                if (related.is_object() && related.value("type", std::string()) == "status"
                        && related.contains("signalId") && related["signalId"].is_string())
                    if (auto status = wsConnection->find_remote_signal(related["signalId"]);
                            status && !signals.count(status->id()) && status->metadata().rule() == wss::rule_types::constant_rule)
                    {
                        entry->statusEntry = createSignalEntry(status);
                        entry->statusEntry->statusOf = entry;
                        onRemoteSignalMetadataChanged(entry->statusEntry);
                    }
    }

    catch (const std::exception& ex)
    {
        LOG_E("Cannot understand new metadata for signal {}: {}: {}",
            entry->ptr->id(), ex.what(), entry->ptr->metadata().json().dump());
        entry->descriptor = nullptr;
        entry->domainEntry = nullptr;

        // a signal that cannot be published would keep its fetch subscription, and the device its stream, for good
        if (entry->fetching)
        {
            entry->fetching = false;
            entry->ptr->unsubscribe();
        }
    }

    if (entry->descriptor.assigned() && entry->isPublished)
        emitDescriptorChangedEvents(entry);
    if (entry->descriptor.assigned() && !entry->isPublished)
        publishSignalEntry(entry);
}

void WsStreaming::emitDescriptorChangedEvents(const std::shared_ptr<WsStreamingRemoteSignalEntry>& entry)
{
    auto packet = DataDescriptorChangedEventPacket(entry->descriptor, nullptr);
    onPacket(entry->ptr->id(), packet);

    // propagate to signals that use this signal as their domain
    packet = DataDescriptorChangedEventPacket(nullptr, entry->descriptor);
    for (const auto& [id, dataSignalEntry] : signals)
    {
        if (dataSignalEntry != entry &&
            dataSignalEntry->domainEntry == entry &&
            dataSignalEntry->isPublished)
            onPacket(dataSignalEntry->ptr->id(), packet);
    }
}

void WsStreaming::publishSignalEntry(const std::shared_ptr<WsStreamingRemoteSignalEntry>& entry)
{
    LOG_I("Signal {} is now ready, publishing it", entry->ptr->id());

    entry->isPublished = true;

    // a throw from here would escape into the Boost.Asio I/O thread and terminate the process
    try
    {
        addToAvailableSignals(entry->ptr->id());
        onSignalAvailable(
            entry->ptr,
            entry->domainEntry && entry->domainEntry->isPublished ? entry->domainEntry->ptr : nullptr,
            entry->descriptor);

        // link the published signals that use this one as their domain; the event goes before the link, as
        // setMirroredDomainSignal() caches the domain descriptor and readers only get events that change it
        for (const auto& [id, dependent] : signals)
            if (dependent != entry && dependent->domainEntry == entry && dependent->isPublished)
            {
                onPacket(dependent->ptr->id(), DataDescriptorChangedEventPacket(nullptr, entry->descriptor));
                onDomainSignalChanged(dependent->ptr, entry->ptr);
            }
    }

    catch (const std::exception& ex)
    {
        LOG_E("Failed to register signal {} with openDAQ: {}", entry->ptr->id(), ex.what());
    }

    // openDAQ's subscribe requests are posted to this thread, so they reach the peer after this unsubscribe
    if (entry->fetching)
    {
        entry->fetching = false;
        entry->ptr->unsubscribe();
    }
}

std::shared_ptr<WsStreamingRemoteSignalEntry> WsStreaming::resolveDomainEntry(
    const std::shared_ptr<WsStreamingRemoteSignalEntry>& entry)
{
    // a status signal names no domain signal: it has that of the signal it belongs to
    if (auto owner = entry->statusOf.lock())
        return owner->domainEntry;

    std::string tableId = entry->ptr->metadata().table_id();

    if (tableId.empty() || tableId == entry->ptr->id())
        return nullptr;

    // openDAQ servers advertise domain signals and use the domain signal's ID as the table ID
    if (auto it = signals.find(tableId); it != signals.end() && it->second != entry)
        return it->second;

    // other devices reference a hidden domain signal via "relatedSignals", with the relation type
    // "domain" (LT streaming specification) or "time"
    std::string domainSignalId;
    const auto& metadataJson = entry->ptr->metadata().json();

    if (auto relatedIt = metadataJson.find("relatedSignals");
            relatedIt != metadataJson.end() && relatedIt->is_array())
        for (const auto& related : *relatedIt)
            if (related.is_object()
                    && (related.value("type", std::string()) == "domain"
                        || related.value("type", std::string()) == "time")
                    && related.contains("signalId")
                    && related["signalId"].is_string())
            {
                domainSignalId = related["signalId"];
                break;  // first domain entry wins
            }

    if (domainSignalId.empty() || domainSignalId == entry->ptr->id())
        return nullptr;

    if (auto it = signals.find(domainSignalId); it != signals.end() && it->second != entry)
        return it->second;

    if (!wsConnection)
        return nullptr;

    // the connection knows hidden signals: the peer's acks/metadata create remote signal objects
    auto domainSignal = wsConnection->find_remote_signal(domainSignalId);
    if (!domainSignal)
        return nullptr;

    LOG_D("Discovered hidden domain signal {} of signal {}", domainSignalId, entry->ptr->id());

    auto domainEntry = createSignalEntry(domainSignal);

    // process its already-received metadata now so it publishes before the referencing signal
    // (if the metadata hasn't arrived yet, its later arrival publishes the entry instead); the
    // link goes first, so that the publication links a referencing signal that is published already
    entry->domainEntry = domainEntry;
    if (!domainSignal->metadata().json().empty())
        onRemoteSignalMetadataChanged(domainEntry);

    return domainEntry;
}

void WsStreaming::onRemoteSignalDataReceived(
    std::weak_ptr<WsStreamingRemoteSignalEntry> weakEntry,
    std::int64_t domainValue,
    std::size_t sampleCount,
    const void *data,
    std::size_t size)
{
    auto entry = weakEntry.lock();
    if (!entry)
        return;

    // a constant-rule value without a sample count holds from its domain value on, and goes out with the data of its table
    if (sampleCount == 0 && entry->ptr->metadata().rule() == wss::rule_types::constant_rule)
    {
        // while nobody reads it the latest is enough; when no data of its table takes the values, the oldest go
        if (!entry->isSubscribed)
            entry->statusValues.clear();
        else if (entry->statusValues.size() >= 1024)
            entry->statusValues.erase(entry->statusValues.begin());
        entry->statusValues[domainValue].assign(static_cast<const std::uint8_t*>(data), static_cast<const std::uint8_t*>(data) + size);
        if (entry->domainEntry)
            entry->domainEntry->constants.insert(entry);
        return;
    }

    // readers get data once an ack follows openDAQ's latest subscribe, so the fetch's stream causes no gap; after back-to-back
    // requests that ack can be an earlier one's, which shows as one gap; domain signals, never subscribed by openDAQ, always pass
    const bool passes = entry->isDomain || (entry->isSubscribed && !entry->ackPending);

    // a constant-rule signal that is read gets a packet for each block of samples that a signal of its table gets
    std::vector<std::shared_ptr<WsStreamingRemoteSignalEntry>> constants;
    const auto add = [&](const std::shared_ptr<WsStreamingRemoteSignalEntry>& constant)
    {
        if (constant && constant->descriptor.assigned() && !constant->statusValues.empty() && constant->isSubscribed && !constant->ackPending)
            constants.push_back(constant);
    };
    add(entry->statusEntry);
    if (entry->domainEntry)
        for (const auto& held : entry->domainEntry->constants)
            if (const auto constant = held.lock(); constant != entry->statusEntry && constant && constant->domainEntry == entry->domainEntry)
                add(constant);

    if (!entry->descriptor.assigned() || (!passes && constants.empty()))
        return;

    DataPacketPtr domainPacket;
    DataPacketPtr packet;

    if (entry->domainEntry
        && entry->domainEntry->descriptor.assigned())
    {
        if (entry->domainEntry->descriptor.getRule().assigned()
            && entry->domainEntry->descriptor.getRule().getType() == DataRuleType::Linear
            && (
                !entry->domainEntry->lastPacket.assigned()
                || !entry->domainEntry->lastPacket.getOffset().assigned()
                || entry->domainEntry->lastPacket.getOffset() != domainValue
                || entry->domainEntry->lastPacket.getSampleCount() != sampleCount))
        {
            domainPacket = DataPacket(
                entry->domainEntry->descriptor,
                sampleCount,
                domainValue);

            entry->domainEntry->lastPacket = domainPacket;
            onPacket(entry->domainEntry->ptr->id(), domainPacket);
        }

        else
        {
            domainPacket = entry->domainEntry->lastPacket;
        }
    }

    if (domainPacket.assigned())
        for (const auto& constant : constants)
            sendStatusPacket(*constant, entry, domainPacket, domainValue, sampleCount);
    if (!passes)
        return;

    // a constant-rule value that comes with its sample count is a packet of its own
    if (entry->descriptor.getRule().getType() == DataRuleType::Constant)
        packet = DataPacketPtr(ConstantDataPacketWithDomain_Create(
            domainPacket, entry->descriptor, sampleCount, const_cast<void*>(data), nullptr, 0));
    else if (domainPacket.assigned())
        packet = DataPacketWithDomain(
            domainPacket,
            entry->descriptor,
            sampleCount);
    else
        packet = DataPacket(entry->descriptor, sampleCount);

    std::memcpy(
        packet.getRawData(),
        data,
        std::min(
            size,
            packet.getRawDataSize()));

    entry->lastPacket = packet;
    onPacket(entry->ptr->id(), packet);
}

void WsStreaming::sendStatusPacket(
    WsStreamingRemoteSignalEntry& status,
    const std::shared_ptr<WsStreamingRemoteSignalEntry>& source,
    const DataPacketPtr& domainPacket,
    std::int64_t domainValue,
    std::size_t sampleCount)
{
    // nothing is sent until the value at the first sample is known; sample positions need a linear domain
    auto change = status.statusValues.upper_bound(domainValue);
    const auto rule = domainPacket.getDataDescriptor().getRule();
    if (change == status.statusValues.begin() || rule.getType() != DataRuleType::Linear)
        return;

    // each signal of a table brings the same samples: one of them is followed, and another one once that one is not read any more
    if (const auto feeder = status.feeder.lock(); feeder && feeder != source && feeder->isSubscribed)
        return;
    status.feeder = source;

    // the packet's data is the first value, then each change as its 32-bit sample position and its value
    auto values = std::prev(change)->second;
    const auto valueSize = values.size();
    const Int delta = rule.getParameters().get("delta");
    const Int end = domainValue + delta * static_cast<Int>(sampleCount);
    SizeT changeCount = 0;

    for (; change != status.statusValues.end() && change->first < end; ++change, ++changeCount)
    {
        const auto position = static_cast<std::uint32_t>((change->first - domainValue) / delta);
        values.insert(values.end(), reinterpret_cast<const std::uint8_t*>(&position), reinterpret_cast<const std::uint8_t*>(&position + 1));
        values.insert(values.end(), change->second.begin(), change->second.end());
    }

    onPacket(status.ptr->id(), DataPacketPtr(ConstantDataPacketWithDomain_Create(
        domainPacket, status.descriptor, sampleCount, values.data(), values.data() + valueSize, changeCount)));

    // the value that holds at the end of this packet starts the next one
    status.statusValues.erase(status.statusValues.begin(), std::prev(change));
}

void WsStreaming::onRemoteSignalUnsubscribed(std::weak_ptr<WsStreamingRemoteSignalEntry> weakEntry)
{
    auto entry = weakEntry.lock();
    if (!entry)
        return;

    LOG_I("Signal unsubscribed: {}", entry->ptr->id());

    // the device has run the unsubscribe that a held subscribe waited for
    if (std::exchange(entry->subscribeHeld, false))
        entry->ptr->subscribe();

    if (!entry->isSubscribed && entry->ackPending)
    {
        entry->ackPending = false;
        triggerSubscribeAck(entry->ptr->id(), false);
    }
}

void WsStreaming::onRemoteSignalUnavailable(wss::remote_signal_ptr signal)
{
    if (auto signalIt = signals.find(signal->id()); signalIt != signals.end())
    {
        bool wasPublished = signalIt->second->isPublished;
        auto status = signalIt->second->statusEntry;
        signals.erase(signalIt);
        if (wasPublished)
            removeFromAvailableSignals(signal->id());

        // the device never reports a status signal unavailable: it goes with the signal it belongs to
        if (status)
            onRemoteSignalUnavailable(status->ptr);
    }

    onSignalUnavailable(signal);
}

END_NAMESPACE_OPENDAQ_WEBSOCKET_STREAMING
