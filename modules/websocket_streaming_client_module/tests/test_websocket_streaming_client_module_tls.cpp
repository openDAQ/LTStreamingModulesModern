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

#ifdef LT_STREAMING_TLS_WITHOUT_SIGN

TEST_F(WebsocketStreamingClientModuleTest, TlsOptionWithoutSignNeedsNoCertificates)
{
    // Nothing stops the connection before it is made, so it fails only because nothing listens on the port
    auto module = CreateModule();
    ASSERT_THROW(module.createStreaming("daq.lt://127.0.0.1:1/", tlsStreamingConfig(module)), NotFoundException);
}

#else

TEST_F(WebsocketStreamingClientModuleTest, TlsOptionUsesCertificateSettings)
{
    // The default config asks for a client certificate, so a TLS option stops at the missing files
    auto module = CreateModule();
    ASSERT_THROW_MSG(module.createStreaming("daq.lt://127.0.0.1:1/", tlsStreamingConfig(module)),
                     InvalidParameterException,
                     "TLS certificate or key file path is not configured");
}

TEST_F(WebsocketStreamingClientModuleTest, TlsOptionRejectsEmptyCaWithMtlsDisabled)
{
    auto module = CreateModule();
    auto config = tlsStreamingConfig(module);
    config.setPropertyValue(PROPERTY_ENABLE_MTLS_CLIENT, False);

    ASSERT_THROW_MSG(module.createStreaming("daq.lt://127.0.0.1:1/", config),
                     InvalidParameterException,
                     "TLS CA certificate file path is not configured");
}

TEST_F(WebsocketStreamingClientModuleTest, TlsOptionRejectsEmptyCaWithMtlsEnabled)
{
    auto module = CreateModule();
    auto config = tlsStreamingConfig(module);
    config.setPropertyValue(PROPERTY_WSS_CERT_FILE_PATH_CLIENT, "/tmp/cert.pem");
    config.setPropertyValue(PROPERTY_WSS_KEY_FILE_PATH_CLIENT, "/tmp/key.pem");

    ASSERT_THROW_MSG(module.createStreaming("daq.lt://127.0.0.1:1/", config),
                     InvalidParameterException,
                     "TLS CA certificate file path is not configured");
}

TEST_F(WebsocketStreamingClientModuleTest, TlsOptionCompletesPartialConfig)
{
    // A configuration carrying only the transport option is completed with the missing TLS properties.
    // Created directly: the module would get a configuration the core has already completed.
    auto config = PropertyObject();
    config.addProperty(StringProperty(TransportOptionConfigProperty, CONST_LT_TRANSPORT_WSS));

    ASSERT_THROW_MSG((createWithImplementation<IStreaming, WsStreaming>(String("daq.lt://127.0.0.1:1/"), NullContext(), config)),
                     InvalidParameterException,
                     "TLS certificate or key file path is not configured");
}

TEST_F(WebsocketStreamingClientModuleTest, DefaultConfigCertificateSettings)
{
    auto module = CreateModule();
    auto config = module.getAvailableStreamingTypes().get("OpenDAQLTStreaming").createDefaultConfig();
    ASSERT_TRUE(config.assigned());

    ASSERT_TRUE(config.hasProperty(PROPERTY_VERIFY_SERVER_CERT_CLIENT));
    ASSERT_TRUE(config.hasProperty(PROPERTY_ENABLE_MTLS_CLIENT));
    ASSERT_TRUE(config.hasProperty(PROPERTY_WSS_CERT_FILE_PATH_CLIENT));
    ASSERT_TRUE(config.hasProperty(PROPERTY_WSS_KEY_FILE_PATH_CLIENT));
    ASSERT_TRUE(config.hasProperty(PROPERTY_WSS_CA_CERT_FILE_PATH_CLIENT));

    ASSERT_EQ(config.getProperty(PROPERTY_VERIFY_SERVER_CERT_CLIENT).getValueType(), CoreType::ctBool);
    ASSERT_EQ(config.getProperty(PROPERTY_ENABLE_MTLS_CLIENT).getValueType(), CoreType::ctBool);

    ASSERT_EQ(config.getPropertyValue(PROPERTY_VERIFY_SERVER_CERT_CLIENT), DEFAULT_VERIFY_SERVER_CERT);
    ASSERT_EQ(config.getPropertyValue(PROPERTY_ENABLE_MTLS_CLIENT), DEFAULT_ENABLE_MTLS);

    config.setPropertyValue(PROPERTY_ENABLE_MTLS_CLIENT, True);
    ASSERT_TRUE(config.getProperty(PROPERTY_ENABLE_MTLS_CLIENT).getVisible());
    ASSERT_TRUE(config.getProperty(PROPERTY_WSS_CA_CERT_FILE_PATH_CLIENT).getVisible());
    ASSERT_TRUE(config.getProperty(PROPERTY_WSS_CERT_FILE_PATH_CLIENT).getVisible());
    ASSERT_TRUE(config.getProperty(PROPERTY_WSS_KEY_FILE_PATH_CLIENT).getVisible());
    config.setPropertyValue(PROPERTY_ENABLE_MTLS_CLIENT, False);
    ASSERT_TRUE(config.getProperty(PROPERTY_WSS_CA_CERT_FILE_PATH_CLIENT).getVisible());
    ASSERT_FALSE(config.getProperty(PROPERTY_WSS_CERT_FILE_PATH_CLIENT).getVisible());
    ASSERT_FALSE(config.getProperty(PROPERTY_WSS_KEY_FILE_PATH_CLIENT).getVisible());

    // Nothing below the verification switch is meaningful once it is off
    config.setPropertyValue(PROPERTY_ENABLE_MTLS_CLIENT, True);
    config.setPropertyValue(PROPERTY_VERIFY_SERVER_CERT_CLIENT, False);
    ASSERT_TRUE(config.getProperty(PROPERTY_VERIFY_SERVER_CERT_CLIENT).getVisible());
    ASSERT_FALSE(config.getProperty(PROPERTY_ENABLE_MTLS_CLIENT).getVisible());
    ASSERT_FALSE(config.getProperty(PROPERTY_WSS_CA_CERT_FILE_PATH_CLIENT).getVisible());
    ASSERT_FALSE(config.getProperty(PROPERTY_WSS_CERT_FILE_PATH_CLIENT).getVisible());
    ASSERT_FALSE(config.getProperty(PROPERTY_WSS_KEY_FILE_PATH_CLIENT).getVisible());
}

TEST_F(WebsocketStreamingClientModuleTest, TlsOptionWithoutVerificationNeedsNoCa)
{
    auto module = CreateModule();
    auto config = tlsStreamingConfig(module);
    config.setPropertyValue(PROPERTY_VERIFY_SERVER_CERT_CLIENT, False);

    ASSERT_THROW(module.createStreaming("daq.lt://127.0.0.1:1/", config), NotFoundException);
}

#endif
