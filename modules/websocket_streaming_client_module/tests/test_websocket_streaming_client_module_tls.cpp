// Tests for the TLS streaming channel of the LT streaming client module.
// This file is compiled only when DAQMODULES_LT_STREAMING_ENABLE_TLS is on

#include "test_websocket_streaming_client_module.h"

TEST_F(WebsocketStreamingClientModuleTest, TlsOptionNeedsNoCertificates)
{
    // Nothing stops the connection before it is made, so it fails only because nothing listens on the port
    auto module = CreateModule();
    const auto params = streamingParams(module, "daq.lt://127.0.0.1:1/", LtTransportOption(CONST_LT_TRANSPORT_WSS, 1));
    ASSERT_THROW(module.createStreaming2(params), NotFoundException);
}
