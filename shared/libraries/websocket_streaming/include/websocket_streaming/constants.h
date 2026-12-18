#pragma once

#include <cstdint>
#include "common.h"

BEGIN_NAMESPACE_OPENDAQ_WEBSOCKET_STREAMING

static constexpr const char* CONST_LT_WS_SERVICE_NAME = "_opendaq-lt-ws._tcp.local.";
static constexpr const char* CONST_LT_WSS_SERVICE_NAME = "_opendaq-lt-wss._tcp.local.";
// Legacy services of the ws channel: the server announces only the first, the client discovers both
static constexpr const char* CONST_LT_SERVICE_NAME = "_streaming-lt._tcp.local.";
static constexpr const char* CONST_WS_SERVICE_NAME = "_streaming-ws._tcp.local.";

static constexpr const char* CONST_LT_STREAMING_PREFIX = "daq.lt";
static constexpr const char* CONST_WS_STREAMING_PREFIX = "daq.ws";

static constexpr const char* CONST_SERVICE_CAPABILITY = "LT";

static constexpr const char* CONST_LT_TRANSPORT_WS = "ws";
static constexpr const char* CONST_LT_TRANSPORT_WSS = "wss";

static constexpr const char* CONST_LT_STREAMING_ID = "OpenDAQLTStreaming";
static constexpr const char* CONST_LT_STREAMING_SERVER_ID = "OpenDAQLTStreaming";

static constexpr const char* PROPERTY_ENABLE_PLAIN_TRANSPORT_SERVER = "EnablePlainTransport";
static constexpr const char* PROPERTY_ENABLE_WS_CONTROL_PORT_SERVER = "EnableControlPort";
static constexpr const char* PROPERTY_ENABLE_TLS_TRANSPORT_SERVER = "EnableTlsTransport";
static constexpr const char* PROPERTY_WS_STREAMING_PORT_SERVER = "WebsocketStreamingPort";
static constexpr const char* PROPERTY_WS_CONTROL_PORT_SERVER = "WebsocketControlPort";
static constexpr const char* PROPERTY_WSS_STREAMING_PORT_SERVER = "TlsWebsocketStreamingPort";
static constexpr const char* PROPERTY_TLS_CERTIFICATE_PATH_SERVER = "TlsCertificatePath";
static constexpr const char* PROPERTY_TLS_PRIVATE_KEY_PATH_SERVER = "TlsPrivateKeyPath";
static constexpr const char* PROPERTY_PATH_SERVER = "Path";

static constexpr const char* PROPERTY_WS_STREAMING_PORT_CLIENT = "Port";            // to not break existing configs this property is named "Port" instead of "WebsocketStreamingPort"


static constexpr bool DEFAULT_ENABLE_PLAIN_TRANSPORT = true;
static constexpr bool DEFAULT_ENABLE_WS_CONTROL_PORT = true;
static constexpr bool DEFAULT_ENABLE_TLS_TRANSPORT = false;
static constexpr std::uint16_t DEFAULT_WS_STREAMING_PORT = 7414;
static constexpr std::uint16_t DEFAULT_WS_CONTROL_PORT = 7438;
static constexpr std::uint16_t DEFAULT_WSS_STREAMING_PORT = 7415;
static constexpr const char* DEFAULT_TLS_CERTIFICATE_PATH = "";
static constexpr const char* DEFAULT_TLS_PRIVATE_KEY_PATH = "";


END_NAMESPACE_OPENDAQ_WEBSOCKET_STREAMING

