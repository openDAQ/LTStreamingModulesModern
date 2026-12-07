// Tests for the TLS streaming channel of the LT streaming client module.
// This file is compiled only when DAQMODULES_LT_STREAMING_ENABLE_TLS is on

#include "test_websocket_streaming_client_module.h"

namespace
{

// Selects the TLS channel at port 1, where nothing listens: a connection that gets past its settings fails as unreachable
PropertyObjectPtr tlsStreamingConfig(const ModulePtr& module)
{
    auto config = module.getAvailableStreamingTypes().get("OpenDAQLTStreaming").createDefaultConfig();
    config.setPropertyValue(TransportOptionConfigProperty, CONST_LT_TRANSPORT_WSS);
    config.setPropertyValue(PROPERTY_WS_STREAMING_PORT_CLIENT, 1);
    return config;
}

}

TEST_F(WebsocketStreamingClientModuleTest, TlsOptionNeedsNoCertificates)
{
    // Nothing stops the connection before it is made, so it fails only because nothing listens on the port
    auto module = CreateModule();
    ASSERT_THROW(module.createStreaming("daq.lt://127.0.0.1:1/", tlsStreamingConfig(module)), NotFoundException);
}
