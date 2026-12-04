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

#pragma once

#include <opendaq/opendaq.h>
#include <websocket_streaming/common.h>
#include <websocket_streaming/constants.h>

BEGIN_NAMESPACE_OPENDAQ_WEBSOCKET_STREAMING

/// @brief Creates the LT transport option with the given id at the given port.
/// - "ws": plaintext.
/// - "wss": TLS.
/// - "wss-mtls": TLS, and the client presents a certificate.
/// @throws NotFoundException for any other id.
inline TransportOptionPtr LtTransportOption(const StringPtr& id, Int port)
{
    if (id == CONST_LT_TRANSPORT_WS)
        return TransportOptionBuilder(id).setPort(port).setDescription("WebSocket").build();
    if (id == CONST_LT_TRANSPORT_WSS)
        return TransportOptionBuilder(id)
            .setPort(port)
            .setSecurityMode(SecurityMode::Encrypted)
            .setDescription("WebSocket over TLS")
            .build();
    if (id == CONST_LT_TRANSPORT_WSS_MTLS)
        return TransportOptionBuilder(id)
            .setPort(port)
            .setSecurityMode(SecurityMode::Encrypted)
            .setCertificateRequired(True)
            .setDescription("WebSocket over TLS with a client certificate")
            .build();

    DAQ_THROW_EXCEPTION(NotFoundException, "There is no LT transport option \"{}\"", id);
}

/// @brief Creates the transport options this build supports, at their default ports, plaintext first.
/// - "wss" needs a build with DAQMODULES_LT_STREAMING_ENABLE_TLS.
/// - "wss-mtls" also needs the certificate settings, which LT_STREAMING_TLS_WITHOUT_SIGN leaves out.
inline DictPtr<IString, ITransportOption> DefaultLtTransportOptions()
{
    auto options = Dict<IString, ITransportOption>();
    options.set(CONST_LT_TRANSPORT_WS, LtTransportOption(CONST_LT_TRANSPORT_WS, DEFAULT_WS_STREAMING_PORT));
#if DAQMODULES_LT_STREAMING_ENABLE_TLS
    options.set(CONST_LT_TRANSPORT_WSS, LtTransportOption(CONST_LT_TRANSPORT_WSS, DEFAULT_WSS_STREAMING_PORT));
#ifndef LT_STREAMING_TLS_WITHOUT_SIGN
    options.set(CONST_LT_TRANSPORT_WSS_MTLS, LtTransportOption(CONST_LT_TRANSPORT_WSS_MTLS, DEFAULT_WSS_STREAMING_PORT));
#endif
#endif
    return options;
}

END_NAMESPACE_OPENDAQ_WEBSOCKET_STREAMING
