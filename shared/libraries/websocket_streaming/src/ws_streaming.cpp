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
#include "websocket_streaming/constants.h"

#include <websocket_streaming/common.h>
#include <websocket_streaming/lt_transport_options.h>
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

#ifndef LT_STREAMING_TLS_WITHOUT_SIGN

void addCertificateProperties(const PropertyObjectPtr& defaultConfig)
{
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
}

#endif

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
        .setAvailableTransportOptions(DefaultLtTransportOptions())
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

    // A daq.lt:// connection runs over the transport option its config selects
    if (!isSecureChannel && effectiveConfig.hasProperty(TransportOptionConfigProperty))
    {
        const StringPtr optionId = effectiveConfig.getPropertyValue(TransportOptionConfigProperty);
        if (!DefaultLtTransportOptions().hasKey(optionId))
            DAQ_THROW_EXCEPTION(NotFoundException, "The LT client has no transport option \"{}\"", optionId);

        if (optionId != CONST_LT_TRANSPORT_WS)
        {
            isSecureChannel = true;
            boost::replace_first(wsConnectionString, "ws://", "wss://");
        }
    }

#if DAQMODULES_LT_STREAMING_ENABLE_TLS

    if (isSecureChannel)
    {
        LOG_I("Secure channel requested, enabling TLS");

#ifdef LT_STREAMING_TLS_WITHOUT_SIGN
        const bool verifyServer = false;
#else
        const bool verifyServer = (effectiveConfig.getPropertyValue(PROPERTY_VERIFY_SERVER_CERT_CLIENT).asPtr<IBoolean>() == True);
#endif

        if (!verifyServer)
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
#ifndef LT_STREAMING_TLS_WITHOUT_SIGN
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
#endif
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

#ifdef LT_STREAMING_TLS_WITHOUT_SIGN
        // This build has no certificate settings to point at: it trusts any server and sends no certificate
        const char* const handshakeHint = "The server may require a client certificate, which this build does not send";
        const char* const rejectionHint = "This usually means the server requires a client certificate, which this build does not send";
#else
        const char* const handshakeHint =
            "Check the server certificate and the configured CA certificate, and the client certificate if mutual TLS is enabled";
        const char* const rejectionHint = "This usually means the server rejected the client certificate";
#endif

        // A failure raised by the TLS layer means the peer was reached but not trusted.
        // That is an authentication problem.
        if (ec.category() == boost::asio::error::get_ssl_category())
        {
            DAQ_THROW_EXCEPTION(AuthenticationFailedException,
                "TLS handshake with {} failed: {}. {}",
                connectionString.toStdString(), ec.message(), handshakeHint);
        }

        if (isTlsRejection(isSecureChannel, ec))
        {
            DAQ_THROW_EXCEPTION(AuthenticationFailedException,
                "Failed to connect to {}: the peer closed the TLS connection during or right after "
                "the handshake ({}). {}",
                connectionString.toStdString(), ec.message(), rejectionHint);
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
    obj.addProperty(StringPropertyBuilder(TransportOptionConfigProperty, CONST_LT_TRANSPORT_WS)
                        .setSelectionValues(DefaultLtTransportOptions().getKeyList())
                        .build());
    obj.addProperty(IntPropertyBuilder(PROPERTY_WS_STREAMING_PORT_CLIENT, DEFAULT_WS_STREAMING_PORT)
                        .setMinValue(1)
                        .setMaxValue(65535)
                        .build());

#if DAQMODULES_LT_STREAMING_ENABLE_TLS && !defined(LT_STREAMING_TLS_WITHOUT_SIGN)
    addCertificateProperties(obj);
#endif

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

#ifndef LT_STREAMING_TLS_WITHOUT_SIGN
    addCertificateProperties(defaultConfig);
#endif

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

        // A status signal gets its packets from the data of the signal it belongs to (its owner), so the owner's subscription
        // on the device is started when the first of the two is read and stopped when neither is. A hidden status has no
        // subscription of its own: the owner's subscription streams it, and its ack is the owner's ack. An advertised status
        // also has its own subscription, and is acked by that one.
        const auto& entry = signalIt->second;
        const auto owner = entry->statusOf.lock();
        const auto& status = entry->statusEntry;
        entry->isSubscribed = true;
        entry->ackPending = true;
        entry->constantSentUntil.reset();

        if (owner)
        {
            if (owner->isSubscribed && !entry->advertised)
            {
                // the owner's subscription is already started: ack now, or when the device acks it
                entry->ackPending = owner->streamAckPending;
                if (!entry->ackPending)
                    triggerSubscribeAck(signalId, true);
            }
            else if (!owner->isSubscribed)
            {
                startStream(owner);
            }

            if (entry->advertised)
                startStream(entry);
            return;
        }

        // the subscription is already started for the status: ack now, or when the device acks it
        if (status && status->isSubscribed)
        {
            entry->ackPending = entry->streamAckPending;
            if (!entry->ackPending)
                triggerSubscribeAck(signalId, true);
            return;
        }

        startStream(entry);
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

        // a status signal shares the subscription of the signal it belongs to (see subscribeRemoteSignal())
        const auto& entry = signalIt->second;
        const auto owner = entry->statusOf.lock();
        const auto& status = entry->statusEntry;
        entry->isSubscribed = false;
        entry->ackPending = true;

        if (owner)
        {
            if (entry->advertised)
                stopStream(entry);
            if (!owner->isSubscribed)
                stopStream(owner);
        }

        // the subscription stays started for the other one: nothing goes to the device, so the ack is given here
        if ((owner && owner->isSubscribed && !entry->advertised) || (status && status->isSubscribed))
        {
            entry->ackPending = false;
            triggerSubscribeAck(signalId, false);
        }
        else if (!owner)
        {
            stopStream(entry);
        }
    }

    else
    {
        LOG_E("No such signal");
    }
}

void WsStreaming::startStream(const std::shared_ptr<WsStreamingRemoteSignalEntry>& entry)
{
    // ws-streaming counts subscribe() and unsubscribe() calls and sends a request only when the count goes from 0 to 1 or from
    // 1 to 0. An unsubscribe() without a subscribe() before it would make the count wrap, and the device would then get no
    // later subscribe. So a subscription is started only if it is not started yet, and stopped only if it is started.
    if (std::exchange(entry->streamStarted, true))
        return;

    // A device can ack an unsubscribe before it has run it, and drops a subscribe that arrives in the meantime. So while
    // the signal is still subscribed on the device, the subscribe waits for the unsubscribed ack. A domain signal does not
    // wait: the device keeps it subscribed for its value signals, so that ack never comes.
    entry->streamAckPending = true;
    entry->subscribeHeld = !entry->isDomain && entry->ptr->is_subscribed();
    if (!entry->subscribeHeld)
        entry->ptr->subscribe();
}

void WsStreaming::stopStream(const std::shared_ptr<WsStreamingRemoteSignalEntry>& entry)
{
    // see startStream()
    if (!std::exchange(entry->streamStarted, false))
        return;

    // a waiting subscribe is sent first, so the device gets every request in order and a missing ack delays at most one subscribe
    if (std::exchange(entry->subscribeHeld, false))
        entry->ptr->subscribe();
    entry->ptr->unsubscribe();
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
    entry->advertised = true;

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

    // a hidden status signal has no subscription of its own: it is acked below, with the signal it belongs to
    if (entry->statusOf.lock() && !entry->advertised)
        return;

    entry->streamAckPending = false;

    // acks of the fetch do not reach openDAQ; after back-to-back requests, an earlier request's ack can answer the latest
    const auto hiddenStatus = entry->statusEntry && !entry->statusEntry->advertised ? entry->statusEntry : nullptr;
    for (const auto& acked : { entry, hiddenStatus })
        if (acked && acked->isSubscribed && acked->ackPending)
        {
            acked->ackPending = false;
            triggerSubscribeAck(acked->ptr->id(), true);
        }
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
        entry->constantSentUntil.reset();
        entry->descriptor = metadataToDescriptor(entry->ptr->metadata());
        entry->domainEntry = resolveDomainEntry(entry);

        // a status signal has the domain of the signal it belongs to (see resolveDomainEntry()), also when that signal is
        // described again with another one: the status's packets are sent with that domain signal's packets
        if (entry->statusEntry)
            entry->statusEntry->domainEntry = entry->domainEntry;

        // constant-rule values cached with another sample size, or for a signal that no longer has constant rule, do not fit the
        // new descriptor
        if (!entry->constantValues.empty()
                && (entry->constantValues.begin()->second.size() != entry->descriptor.getSampleSize()
                    || !entry->descriptor.getRule().assigned()
                    || entry->descriptor.getRule().getType() != DataRuleType::Constant))
            entry->constantValues.clear();

        if (entry->domainEntry)
        {
            entry->domainEntry->isDomain = true;
            LOG_D("Signal {} domain now points to {}", entry->ptr->id(), entry->domainEntry->ptr->id());
        }
        else
        {
            LOG_D("Signal {} domain now points to nullptr", entry->ptr->id());
        }

        // after the domain: a status signal has the domain of the signal it belongs to
        resolveStatusEntry(entry);
        pairTableStatus(entry);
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
    // a status signal names no domain signal, and its table ID need not be a signal ID: it has the domain of the signal
    // it belongs to
    if (const auto owner = entry->statusOf.lock())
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

void WsStreaming::resolveStatusEntry(const std::shared_ptr<WsStreamingRemoteSignalEntry>& entry)
{
    const auto& metadataJson = entry->ptr->metadata().json();
    const auto relatedIt = metadataJson.find("relatedSignals");
    if (relatedIt == metadataJson.end() || !relatedIt->is_array())
        return;

    for (const auto& related : *relatedIt)
    {
        if (!related.is_object()
                || related.value("type", std::string()) != "status"
                || !related.contains("signalId")
                || !related["signalId"].is_string())
            continue;

        const std::string statusSignalId = related["signalId"];

        // known already: the linked status signal, or a signal the device advertises, which has a subscription of its own
        if (statusSignalId == entry->ptr->id() || signals.count(statusSignalId) || !wsConnection)
            return;

        // the device does not advertise a status signal: the connection knows it from the device's subscribe of it, which
        // comes with the subscribe of the signal it belongs to
        auto statusSignal = wsConnection->find_remote_signal(statusSignalId);
        if (!statusSignal)
            return;

        LOG_D("Discovered hidden status signal {} of signal {}", statusSignalId, entry->ptr->id());

        // the link goes first, so that the status signal finds its domain; if its metadata has not arrived yet, its later
        // arrival publishes it
        auto statusEntry = createSignalEntry(statusSignal);

        // This signal may already have a status: a constant-rule signal of its table that pairTableStatus() paired with it
        // before this named one was known. The named one replaces it, so the old one is unlinked. If the old one is being
        // read and this signal is not, this signal's subscription was started only for the old one; nobody needs it now, so
        // it is stopped.
        if (const auto previous = entry->statusEntry; previous && previous != statusEntry)
        {
            previous->statusOf.reset();
            if (previous->isSubscribed && !entry->isSubscribed)
                stopStream(entry);
        }

        statusEntry->statusOf = entry;
        entry->statusEntry = statusEntry;
        if (!statusSignal->metadata().json().empty())
            onRemoteSignalMetadataChanged(statusEntry);

        return;  // first status entry wins
    }
}

void WsStreaming::pairTableStatus(const std::shared_ptr<WsStreamingRemoteSignalEntry>& entry)
{
    // A device that names no status signal (HBK 3070) still has a constant-rule signal in the table of a value signal, and
    // its data does not tell how many samples a value holds for. It is taken as the status of the table's explicit-rule
    // signal, whose data gives the samples. Signals of one table have the same domain signal; when the table has several
    // explicit-rule signals, the first one found is taken.
    const auto ruleOf = [](const std::shared_ptr<WsStreamingRemoteSignalEntry>& signal)
    {
        return signal->descriptor.assigned() && signal->descriptor.getRule().assigned()
            ? signal->descriptor.getRule().getType()
            : DataRuleType::Other;
    };

    if (!entry->domainEntry)
        return;

    const bool isStatus = ruleOf(entry) == DataRuleType::Constant && !entry->statusOf.lock();
    const bool isOwner = ruleOf(entry) == DataRuleType::Explicit && !entry->statusEntry;
    if (!isStatus && !isOwner)
        return;

    for (const auto& [id, other] : signals)
    {
        if (other == entry || other->domainEntry != entry->domainEntry)
            continue;

        if (isStatus && ruleOf(other) == DataRuleType::Explicit && !other->statusEntry)
        {
            entry->statusOf = other;
            other->statusEntry = entry;
        }
        else if (isOwner && ruleOf(other) == DataRuleType::Constant && !other->statusOf.lock())
        {
            other->statusOf = entry;
            entry->statusEntry = other;
        }
        else
            continue;

        const auto& owner = isOwner ? entry : other;
        const auto& status = owner->statusEntry;
        LOG_D("Signal {} is taken as the status of signal {} of its table", status->ptr->id(), owner->ptr->id());

        // The status may be read already: openDAQ subscribed it before this pairing, so subscribeRemoteSignal() found no owner
        // and started only the status's own subscription. Its packets need the owner's data, so the owner's subscription is
        // started now. When the status is unsubscribed, unsubscribeRemoteSignal() stops it again.
        if (status->isSubscribed && !owner->isSubscribed)
            startStream(owner);
        return;
    }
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

    // A linear-rule signal (a time signal) has no samples on the wire: its data is only a value index and the domain value
    // at that index, which ws-streaming applies to its table and then reports here with a sample count of 0. Its packets
    // are made below instead, from the data of each value signal that uses it as the domain: offset and sample count come from
    // that value signal data. A packet made here (from linear-rule) would have no samples, and it would also become the time signal's last packet,
    // which the next data of another signal of the table compares with to share the domain packet rather of making a new one.
    if (entry->descriptor.assigned()
            && entry->descriptor.getRule().assigned()
            && entry->descriptor.getRule().getType() == DataRuleType::Linear)
        return;

    // A constant-rule signal has no sample count on the wire either: its data is a value and the domain value from which it
    // holds. It makes no packet here; the value is kept, and its packets are made with the domain packets of its table below.
    // While the signal is not read only the latest value is kept, which is the one a later read starts with; while it is
    // read but no value signal of its table makes domain packets, the oldest values go.
    if (entry->descriptor.assigned()
            && entry->descriptor.getRule().assigned()
            && entry->descriptor.getRule().getType() == DataRuleType::Constant)
    {
        if (!entry->isSubscribed)
            entry->constantValues.clear();
        else if (entry->constantValues.size() >= 1024)
            entry->constantValues.erase(entry->constantValues.begin());

        const auto *bytes = static_cast<const std::uint8_t *>(data);
        entry->constantValues[domainValue].assign(bytes, bytes + size);
        return;
    }

    // readers get data once an ack follows openDAQ's latest subscribe, so the fetch's stream causes no gap; after back-to-back
    // requests that ack can be an earlier one's, which shows as one gap; domain signals, never subscribed by openDAQ, always pass
    const bool passes = entry->isDomain || (entry->isSubscribed && !entry->ackPending);

    // the data of a signal that is not read still makes the domain packets of its table while a constant-rule signal of the
    // table is read, such as its status signal, which the device streams only with it
    const auto feedsConstants = [&]
    {
        if (!entry->domainEntry)
            return false;
        for (const auto& [id, constant] : signals)
            if (constant->domainEntry == entry->domainEntry && !constant->constantValues.empty()
                    && constant->isSubscribed && !constant->ackPending)
                return true;
        return false;
    };

    if (!entry->descriptor.assigned() || (!passes && !feedsConstants()))
        return;

    DataPacketPtr domainPacket;
    DataPacketPtr packet;

    if (entry->domainEntry
        && entry->domainEntry->descriptor.assigned())
    {
        // the packets of a linear-rule domain signal are made here, from this value signal's data: the offset is the domain
        // value of its first sample and the sample count is its own; the packet is sent on the domain signal and kept as its
        // last packet, unless that last packet already starts at the same domain value
        if (entry->domainEntry->descriptor.getRule().assigned()
            && entry->domainEntry->descriptor.getRule().getType() == DataRuleType::Linear
            && (
                !entry->domainEntry->lastPacket.assigned()
                || !entry->domainEntry->lastPacket.getOffset().assigned()
                || entry->domainEntry->lastPacket.getOffset() != domainValue))
        {
            domainPacket = DataPacket(
                entry->domainEntry->descriptor,
                sampleCount,
                domainValue);

            entry->domainEntry->lastPacket = domainPacket;
            onPacket(entry->domainEntry->ptr->id(), domainPacket);
            sendConstantPackets(entry->domainEntry, domainPacket);
        }

        // another value signal of the table has made the domain packet for the same domain value, or the domain signal has
        // explicit rule and sends its own packets: the last one is shared
        else
        {
            domainPacket = entry->domainEntry->lastPacket;
        }
    }

    // let through for the domain packets only: the signal itself is not read
    if (!passes)
        return;

    if (domainPacket.assigned())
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

void WsStreaming::sendConstantPackets(
    const std::shared_ptr<WsStreamingRemoteSignalEntry>& domainEntry,
    const DataPacketPtr& domainPacket)
{
    const Int start = domainPacket.getOffset().getIntValue();
    const Int delta = domainEntry->descriptor.getRule().getParameters().get("delta");
    const SizeT sampleCount = domainPacket.getSampleCount();
    if (!delta || !sampleCount)
        return;

    const Int end = start + delta * static_cast<Int>(sampleCount);

    for (const auto& [id, constant] : signals)
    {
        if (constant->domainEntry != domainEntry
                || constant->constantValues.empty()
                || !constant->isSubscribed
                || constant->ackPending)
            continue;

        // a packet for samples the signal got already: another value signal of the table made it, behind the one before
        if (constant->constantSentUntil && start < *constant->constantSentUntil)
            continue;

        // nothing is sent until the value that holds at the packet's first sample is known
        auto change = constant->constantValues.upper_bound(start);
        if (change == constant->constantValues.begin())
            continue;

        // the packet's data is the value at the first sample, then each change in the packet as its 32-bit sample position
        // and its value
        auto values = std::prev(change)->second;
        const auto valueSize = values.size();
        SizeT changeCount = 0;

        for (; change != constant->constantValues.end() && change->first < end; ++change, ++changeCount)
        {
            const auto position = static_cast<std::uint32_t>((change->first - start) / delta);
            const auto *positionBytes = reinterpret_cast<const std::uint8_t *>(&position);
            values.insert(values.end(), positionBytes, positionBytes + sizeof(position));
            values.insert(values.end(), change->second.begin(), change->second.end());
        }

        onPacket(id, DataPacketPtr(ConstantDataPacketWithDomain_Create(
            domainPacket,
            constant->descriptor,
            sampleCount,
            values.data(),
            changeCount ? values.data() + valueSize : nullptr,
            changeCount)));
        constant->constantSentUntil = end;

        // the value that holds at the end of the packet starts the next one
        constant->constantValues.erase(constant->constantValues.begin(), std::prev(change));
    }
}

void WsStreaming::onRemoteSignalUnsubscribed(std::weak_ptr<WsStreamingRemoteSignalEntry> weakEntry)
{
    auto entry = weakEntry.lock();
    if (!entry)
        return;

    LOG_I("Signal unsubscribed: {}", entry->ptr->id());

    // a hidden status signal has no subscription of its own: it is acked below, with the signal it belongs to
    if (entry->statusOf.lock() && !entry->advertised)
        return;

    // the device has run the unsubscribe that a held subscribe waited for
    if (std::exchange(entry->subscribeHeld, false))
        entry->ptr->subscribe();

    const auto hiddenStatus = entry->statusEntry && !entry->statusEntry->advertised ? entry->statusEntry : nullptr;
    for (const auto& acked : { entry, hiddenStatus })
        if (acked && !acked->isSubscribed && acked->ackPending)
        {
            acked->ackPending = false;
            triggerSubscribeAck(acked->ptr->id(), false);
        }
}

void WsStreaming::onRemoteSignalUnavailable(wss::remote_signal_ptr signal)
{
    std::shared_ptr<WsStreamingRemoteSignalEntry> entry;

    if (auto signalIt = signals.find(signal->id()); signalIt != signals.end())
    {
        entry = signalIt->second;
        signals.erase(signalIt);
        if (entry->isPublished)
            removeFromAvailableSignals(signal->id());
    }

    onSignalUnavailable(signal);

    if (!entry)
        return;

    // a status signal that goes away stops the subscription of its owner if it was the only one reading it
    if (const auto owner = entry->statusOf.lock())
    {
        owner->statusEntry = nullptr;
        if (entry->isSubscribed && !owner->isSubscribed && signals.count(owner->ptr->id()))
            stopStream(owner);
    }

    // a hidden status signal goes away with its owner, as the device never advertised it; an advertised one stays
    if (const auto status = entry->statusEntry)
    {
        status->statusOf.reset();
        if (!status->advertised)
            onRemoteSignalUnavailable(status->ptr);
    }
}

END_NAMESPACE_OPENDAQ_WEBSOCKET_STREAMING
