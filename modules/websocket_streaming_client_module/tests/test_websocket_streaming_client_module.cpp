#include "test_websocket_streaming_client_module.h"
#include <set>

TEST_F(WebsocketStreamingClientModuleTest, CreateModule)
{
    IModule* module = nullptr;
    ErrCode errCode = createModule(&module, NullContext());
    ASSERT_TRUE(OPENDAQ_SUCCEEDED(errCode));

    ASSERT_NE(module, nullptr);
    module->releaseRef();
}

TEST_F(WebsocketStreamingClientModuleTest, ModuleName)
{
    auto module = CreateModule();
    ASSERT_EQ(module.getModuleInfo().getName(), "OpenDAQWebsocketClientModule");
}

TEST_F(WebsocketStreamingClientModuleTest, VersionAvailable)
{
    auto module = CreateModule();
    ASSERT_TRUE(module.getModuleInfo().getVersionInfo().assigned());
}

TEST_F(WebsocketStreamingClientModuleTest, VersionCorrect)
{
    auto module = CreateModule();
    auto version = module.getModuleInfo().getVersionInfo();

    ASSERT_EQ(version.getMajor(), WS_STREAM_CL_MODULE_MAJOR_VERSION);
    ASSERT_EQ(version.getMinor(), WS_STREAM_CL_MODULE_MINOR_VERSION);
    ASSERT_EQ(version.getPatch(), WS_STREAM_CL_MODULE_PATCH_VERSION);
}

TEST_F(WebsocketStreamingClientModuleTest, EnumerateDevices)
{
    auto module = CreateModule();

    ListPtr<IDeviceInfo> deviceInfo;
    ASSERT_NO_THROW(deviceInfo = module.getAvailableDevices());
}

TEST_F(WebsocketStreamingClientModuleTest, CreateDeviceConnectionStringNull)
{
    auto module = CreateModule();

    DevicePtr device;
    ASSERT_THROW(device = module.createDevice(nullptr, nullptr), ArgumentNullException);
}

TEST_F(WebsocketStreamingClientModuleTest, CreateDeviceConnectionStringEmpty)
{
    auto module = CreateModule();

    ASSERT_THROW(module.createDevice("", nullptr), InvalidParameterException);
}

TEST_F(WebsocketStreamingClientModuleTest, CreateDeviceConnectionStringInvalid)
{
    auto module = CreateModule();

    ASSERT_THROW(module.createDevice("fdfdfdfdde", nullptr), InvalidParameterException);
}

TEST_F(WebsocketStreamingClientModuleTest, CreateDeviceConnectionStringInvalidId)
{
    auto module = CreateModule();

    ASSERT_THROW(module.createDevice("daqref://devicett3axxr1", nullptr), InvalidParameterException);
    ASSERT_THROW(module.createDevice("daq.opcua://devicett3axxr1", nullptr), InvalidParameterException);
}

TEST_F(WebsocketStreamingClientModuleTest, CreateStreamingWithNullArguments)
{
    auto module = CreateModule();

    DevicePtr device;
    ASSERT_THROW(device = module.createStreaming(nullptr, nullptr), ArgumentNullException);
}

TEST_F(WebsocketStreamingClientModuleTest, CreateStreamingWithConnectionStringEmpty)
{
    auto module = CreateModule();

    ASSERT_THROW(module.createStreaming("", nullptr), InvalidParameterException);
}

TEST_F(WebsocketStreamingClientModuleTest, CreateStreamingConnectionStringInvalid)
{
    auto module = CreateModule();

    ASSERT_THROW(module.createStreaming("fdfdfdfdde", nullptr), InvalidParameterException);
}

TEST_F(WebsocketStreamingClientModuleTest, CreateStreamingConnectionStringInvalidId)
{
    auto module = CreateModule();

    ASSERT_THROW(module.createStreaming("daqref://devicett3axxr1", nullptr), InvalidParameterException);
    ASSERT_THROW(module.createStreaming("daq.opcua://devicett3axxr1", nullptr), InvalidParameterException);
}

TEST_F(WebsocketStreamingClientModuleTest, GetAvailableComponentTypes)
{
    const auto module = CreateModule();

    DictPtr<IString, IFunctionBlockType> functionBlockTypes;
    ASSERT_NO_THROW(functionBlockTypes = module.getAvailableFunctionBlockTypes());
    ASSERT_EQ(functionBlockTypes.getCount(), 0u);

    DictPtr<IString, IDeviceType> deviceTypes;
    ASSERT_NO_THROW(deviceTypes = module.getAvailableDeviceTypes());
    ASSERT_TRUE(deviceTypes.hasKey("OpenDAQLTStreaming"));
    ASSERT_EQ(deviceTypes.get("OpenDAQLTStreaming").getId(), "OpenDAQLTStreaming");
    ASSERT_TRUE(deviceTypes.hasKey("OpenDAQLTStreamingOld"));
    ASSERT_EQ(deviceTypes.get("OpenDAQLTStreamingOld").getId(), "OpenDAQLTStreamingOld");
    ASSERT_EQ(deviceTypes.getCount(), 2u);

    DictPtr<IString, IServerType> serverTypes;
    ASSERT_NO_THROW(serverTypes = module.getAvailableServerTypes());
    ASSERT_EQ(serverTypes.getCount(), 0u);
}

TEST_F(WebsocketStreamingClientModuleTest, GetAvailableStreamingTypes)
{
    const auto module = CreateModule();

    DictPtr<IString, IStreamingType> streamingTypes;
    ASSERT_NO_THROW(streamingTypes = module.getAvailableStreamingTypes());

    ASSERT_TRUE(streamingTypes.hasKey("OpenDAQLTStreaming"));
    ASSERT_EQ(streamingTypes.get("OpenDAQLTStreaming").getId(), "OpenDAQLTStreaming");
    ASSERT_EQ(streamingTypes.getCount(), 1u);
}

TEST_F(WebsocketStreamingClientModuleTest, CreateFunctionBlockIdNull)
{
    auto module = CreateModule();

    FunctionBlockPtr functionBlock;
    ASSERT_THROW(functionBlock = module.createFunctionBlock(nullptr, nullptr, "fb"), ArgumentNullException);
}

TEST_F(WebsocketStreamingClientModuleTest, CreateFunctionBlockIdEmpty)
{
    auto module = CreateModule();

    ASSERT_THROW(module.createFunctionBlock("", nullptr, "fb"), NotFoundException);
}

#ifdef DAQMODULES_LT_STREAMING_SDK_3_40

TEST_F(WebsocketStreamingClientModuleTest, FormConnectionStringKeepsPortAndPath)
{
    ConnectionParameters params;
    const auto result = formConnectionString("daq.lt://host:1234/foo", nullptr, &params);

    ASSERT_EQ(result, "daq.lt://host:1234/foo");
    ASSERT_EQ(params.host, "host");
    ASSERT_EQ(params.port, 1234);
    ASSERT_EQ(params.path, "/foo");
}

#else

TEST_F(WebsocketStreamingClientModuleTest, FormConnectionStringTakesGivenPortNotStringPort)
{
    ConnectionParameters params;
    const auto result = formConnectionString("daq.lt://host:1234/foo", 7500, &params);

    ASSERT_EQ(result, "daq.lt://host:7500/foo");
    ASSERT_EQ(params.host, "host");
    ASSERT_EQ(params.port, 7500);
    ASSERT_EQ(params.path, "/foo");
}

#endif

TEST_F(WebsocketStreamingClientModuleTest, FormConnectionStringDefaultsPath)
{
    ConnectionParameters params;
    parseConnectionString("daq.lt://host:1234", &params);

    ASSERT_EQ(params.path, "");
}

#ifdef DAQMODULES_LT_STREAMING_SDK_3_40

TEST_F(WebsocketStreamingClientModuleTest, FormConnectionStringNoPortNoConfig0)
{
    const auto result = formConnectionString("daq.lt://host", nullptr);
    const auto expected = std::string("daq.lt://host");
    ASSERT_EQ(result, expected);
}

TEST_F(WebsocketStreamingClientModuleTest, FormConnectionStringTakesPortFromConfig)
{
    auto config = PropertyObject();
    config.addProperty(IntProperty(PROPERTY_WS_STREAMING_PORT_CLIENT, 7414));

    ConnectionParameters params;
    formConnectionString("daq.lt://host", config, &params);
    ASSERT_EQ(params.port, 7414);
}

TEST_F(WebsocketStreamingClientModuleTest, FormConnectionStringNormalizesOldStylePrefixes)
{
    ASSERT_EQ(formConnectionString("daq.ws://host:1234/", nullptr), "daq.lt://host:1234/");
}

TEST_F(WebsocketStreamingClientModuleTest, FormConnectionStringParsesIpv6)
{
    ConnectionParameters params;
    const auto result = formConnectionString("daq.lt://[::1]:1234/", nullptr, &params);

    ASSERT_EQ(result, "daq.lt://[::1]:1234/");
    ASSERT_EQ(params.host, "[::1]");
    ASSERT_EQ(params.port, 1234);
}

TEST_F(WebsocketStreamingClientModuleTest, FormConnectionStringIpv6TakesPortFromConfig)
{
    auto config = PropertyObject();
    config.addProperty(IntProperty(PROPERTY_WS_STREAMING_PORT_CLIENT, 7414));

    ConnectionParameters params;
    formConnectionString("daq.lt://[::1]/", config, &params);

    ASSERT_EQ(params.host, "[::1]");
    ASSERT_EQ(params.port, 7414);
}

#else

TEST_F(WebsocketStreamingClientModuleTest, FormConnectionStringAddsNoPort)
{
    ConnectionParameters params;
    ASSERT_EQ(formConnectionString("daq.lt://host", 7415, &params), "daq.lt://host");
    ASSERT_EQ(params.port, 7415);
}

TEST_F(WebsocketStreamingClientModuleTest, FormConnectionStringNormalizesOldStylePrefixes)
{
    ASSERT_EQ(formConnectionString("daq.ws://host/", 7414), "daq.lt://host/");
}

TEST_F(WebsocketStreamingClientModuleTest, FormConnectionStringParsesIpv6)
{
    ConnectionParameters params;
    const auto result = formConnectionString("daq.lt://[::1]:1234/", 7500, &params);

    ASSERT_EQ(result, "daq.lt://[::1]:7500/");
    ASSERT_EQ(params.host, "[::1]");
    ASSERT_EQ(params.port, 7500);
}

#endif

TEST_F(WebsocketStreamingClientModuleTest, FormConnectionStringParsesIpv6WithZoneId)
{
    ConnectionParameters params;
    ASSERT_NO_THROW(parseConnectionString("daq.lt://[fe80::1%eth0]/", &params));
    ASSERT_EQ(params.host, "[fe80::1%eth0]");
}

TEST_F(WebsocketStreamingClientModuleTest, FormConnectionStringParsesPrefixless)
{
    ConnectionParameters params;
    parseConnectionString("host:1234", &params);

    ASSERT_EQ(params.prefix, "");
    ASSERT_EQ(params.host, "host");
#ifdef DAQMODULES_LT_STREAMING_SDK_3_40
    ASSERT_EQ(params.port, 1234);
#endif
}

TEST_F(WebsocketStreamingClientModuleTest, FormConnectionStringThrowsOnUnparsable)
{
    ASSERT_THROW(parseConnectionString(""), InvalidParameterException);
}

TEST_F(WebsocketStreamingClientModuleTest, AcceptsAllPrefixes)
{
    auto module = CreateModule();

    ASSERT_TRUE(acceptsConnectionParameters(module, "daq.lt://h", nullptr));
    ASSERT_TRUE(acceptsConnectionParameters(module, "daq.ws://h", nullptr));
    ASSERT_FALSE(acceptsConnectionParameters(module, "daq.lts://h", nullptr));
}

TEST_F(WebsocketStreamingClientModuleTest, RejectsForeignPrefixes)
{
    auto module = CreateModule();

    ASSERT_FALSE(acceptsConnectionParameters(module, "daq.opcua://h", nullptr));
    ASSERT_FALSE(acceptsConnectionParameters(module, "daqref://h", nullptr));
    ASSERT_FALSE(acceptsConnectionParameters(module, "daq.nd://h", nullptr));
    ASSERT_FALSE(acceptsConnectionParameters(module, "garbage", nullptr));
    ASSERT_FALSE(acceptsConnectionParameters(module, "x daq.lt://h", nullptr));
}

TEST_F(WebsocketStreamingClientModuleTest, AcceptsStreamingRejectsEmpty)
{
    auto module = CreateModule();

    ASSERT_FALSE(acceptsStreamingConnectionParameters(module, "", nullptr));
    ASSERT_FALSE(acceptsStreamingConnectionParameters(module, nullptr, nullptr));
    ASSERT_TRUE(acceptsStreamingConnectionParameters(module, "daq.lt://h", nullptr));
    ASSERT_FALSE(acceptsStreamingConnectionParameters(module, "daq.lts://h", nullptr));
}

TEST_F(WebsocketStreamingClientModuleTest, DefaultStreamingConfig)
{
    auto module = CreateModule();
    const auto type = module.getAvailableStreamingTypes().get("OpenDAQLTStreaming");
    auto config = type.createDefaultConfig();
    ASSERT_TRUE(config.assigned());

    ASSERT_EQ(config.getAllProperties().getCount(), 1u);

    const auto port = config.getProperty(PROPERTY_WS_STREAMING_PORT_CLIENT);
    ASSERT_EQ(port.getValueType(), CoreType::ctInt);
    ASSERT_EQ(config.getPropertyValue(PROPERTY_WS_STREAMING_PORT_CLIENT), DEFAULT_WS_STREAMING_PORT);
    ASSERT_EQ(port.getMinValue(), 1);
    ASSERT_EQ(port.getMaxValue(), 65535);
}

#ifndef DAQMODULES_LT_STREAMING_SDK_3_40

TEST_F(WebsocketStreamingClientModuleTest, TypesListTransportOptions)
{
    // Ports and security modes are checked once, on the server type: all the types list the same options
#if DAQMODULES_LT_STREAMING_ENABLE_TLS
    const std::vector<std::string> expected{CONST_LT_TRANSPORT_WS, CONST_LT_TRANSPORT_WSS};
#else
    const std::vector<std::string> expected{CONST_LT_TRANSPORT_WS};
#endif

    const auto module = CreateModule();
    const auto checkIds = [&expected](const auto& type)
    {
        std::vector<std::string> ids;
        for (const auto& id : type.getAvailableTransportOptions().getKeyList())
            ids.push_back(id.toStdString());
        ASSERT_EQ(ids, expected) << type.getId();
    };

    checkIds(module.getAvailableDeviceTypes().get("OpenDAQLTStreaming"));
    checkIds(module.getAvailableDeviceTypes().get("OpenDAQLTStreamingOld"));
    checkIds(module.getAvailableStreamingTypes().get("OpenDAQLTStreaming"));
}

TEST_F(WebsocketStreamingClientModuleTest, UnknownTransportOptionIsRejected)
{
    auto module = CreateModule();
    const auto option = TransportOptionBuilder("unknown").setPort(1).build();
    ASSERT_THROW_MSG(module.createStreaming2(streamingParams(module, "daq.lt://127.0.0.1:1/", option)),
                     InvalidParameterException,
                     "has no transport option \"unknown\"");
}

TEST_F(WebsocketStreamingClientModuleTest, CreateDeviceWithoutTransportOptionIsNotImplemented)
{
    auto module = CreateModule();
    ASSERT_THROW_MSG(module.createDevice("daq.lt://127.0.0.1:1/", nullptr),
                     NotImplementedException,
                     "The LT client requires a transport option. Use createDevice2 to pass it.");
}

TEST_F(WebsocketStreamingClientModuleTest, CreateStreamingWithoutTransportOptionIsNotImplemented)
{
    auto module = CreateModule();
    ASSERT_THROW_MSG(module.createStreaming("daq.lt://127.0.0.1:1/", nullptr),
                     NotImplementedException,
                     "The LT client requires a transport option. Use createStreaming2 to pass it.");
}

// Nothing listens at ports 1 to 3, so the error names the URL the client connected to

TEST_F(WebsocketStreamingClientModuleTest, StreamingConnectsAtPortOfTransportOption)
{
    auto module = CreateModule();
    const auto params = streamingParams(module, "daq.lt://127.0.0.1:3/", LtTransportOption(CONST_LT_TRANSPORT_WS, 1));
    ASSERT_THROW_MSG(module.createStreaming2(params), NotFoundException, "ws://127.0.0.1:1/");
}

TEST_F(WebsocketStreamingClientModuleTest, StreamingConnectsAtChangedConfigPort)
{
    auto module = CreateModule();
    auto config = WsStreaming::createDefaultConfig();
    config.setPropertyValue(PROPERTY_WS_STREAMING_PORT_CLIENT, 2);

    const auto params = streamingParams(module, "daq.lt://127.0.0.1:3/", LtTransportOption(CONST_LT_TRANSPORT_WS, 1), config);
    ASSERT_THROW_MSG(module.createStreaming2(params), NotFoundException, "ws://127.0.0.1:2/");
}

TEST_F(WebsocketStreamingClientModuleTest, ChangedConfigPortConflictsWithExplicitPort)
{
    auto module = CreateModule();
    auto config = WsStreaming::createDefaultConfig();
    config.setPropertyValue(PROPERTY_WS_STREAMING_PORT_CLIENT, 2);

    const auto params = streamingParams(module, "daq.lt://127.0.0.1:3/", LtTransportOption(CONST_LT_TRANSPORT_WS, 1), config, true);
    ASSERT_THROW_MSG(module.createStreaming2(params), InvalidParameterException, "but the transport config sets port 1");
}

TEST_F(WebsocketStreamingClientModuleTest, PopulateDiscoveredDeviceWsServices)
{
    for (const auto& serviceName : {CONST_LT_WS_SERVICE_NAME, CONST_LT_SERVICE_NAME, CONST_WS_SERVICE_NAME})
    {
        const auto info = populateDiscoveredDevice(makeDiscoveredDevice(serviceName, 7425));
        const auto cap = firstCapability(info);

        ASSERT_EQ(cap.getProtocolId(), CONST_LT_STREAMING_ID) << serviceName;
        ASSERT_EQ(cap.getProtocolName(), CONST_LT_STREAMING_ID) << serviceName;
        ASSERT_EQ(cap.getPrefix(), CONST_LT_STREAMING_PREFIX) << serviceName;
        ASSERT_EQ(cap.getProtocolType(), ProtocolType::Streaming) << serviceName;
        ASSERT_EQ(cap.getConnectionType(), "TCP/IP") << serviceName;
        ASSERT_EQ(cap.getPort(), 7425) << serviceName;
        ASSERT_EQ(info.getDeviceType().getId(), CONST_LT_STREAMING_ID) << serviceName;

        const auto options = cap.getAvailableTransportOptions();
        ASSERT_EQ(options.getKeyList(), List<IString>(CONST_LT_TRANSPORT_WS)) << serviceName;
        ASSERT_EQ(options.get(CONST_LT_TRANSPORT_WS).getPort(), 7425) << serviceName;
        ASSERT_EQ(options.get(CONST_LT_TRANSPORT_WS).getSecurityMode(), SecurityMode::None) << serviceName;
    }
}

TEST_F(WebsocketStreamingClientModuleTest, WssServiceNeedsTlsBuild)
{
    const bool tls = DefaultLtTransportOptions().hasKey(CONST_LT_TRANSPORT_WSS);
    ASSERT_EQ(isSupportedServiceName(CONST_LT_WSS_SERVICE_NAME), tls);
    ASSERT_EQ(populateDiscoveredDevice(makeDiscoveredDevice(CONST_LT_WSS_SERVICE_NAME, 7415)).assigned(), tls);
    if (!tls)
        return;

    const auto cap = firstCapability(populateDiscoveredDevice(makeDiscoveredDevice(CONST_LT_WSS_SERVICE_NAME, 7415)));
    const auto options = cap.getAvailableTransportOptions();
    ASSERT_EQ(options.getKeyList(), List<IString>(CONST_LT_TRANSPORT_WSS));
    ASSERT_EQ(options.get(CONST_LT_TRANSPORT_WSS).getSecurityMode(), SecurityMode::Encrypted);
    ASSERT_EQ(cap.getPort(), 7415);
    ASSERT_EQ(cap.getConnectionStrings()[0], "daq.lt://192.168.1.10:7415/");
}

TEST_F(WebsocketStreamingClientModuleTest, PopulateDiscoveredDevicePrefersTheNewestWsService)
{
    const auto wsPort = [](const DiscoveredServices& services)
    { return firstCapability(populateDiscoveredDevice(services)).getAvailableTransportOptions().get(CONST_LT_TRANSPORT_WS).getPort(); };

    ASSERT_EQ(wsPort({makeDeviceService(CONST_WS_SERVICE_NAME, 7401),
                      makeDeviceService(CONST_LT_SERVICE_NAME, 7402),
                      makeDeviceService(CONST_LT_WS_SERVICE_NAME, 7403)}),
              7403);
    ASSERT_EQ(wsPort({makeDeviceService(CONST_WS_SERVICE_NAME, 7401), makeDeviceService(CONST_LT_SERVICE_NAME, 7402)}), 7402);
    ASSERT_EQ(wsPort({makeDeviceService(CONST_WS_SERVICE_NAME, 7401)}), 7401);
}

TEST_F(WebsocketStreamingClientModuleTest, PopulateDiscoveredDeviceOfBothChannels)
{
    if (!DefaultLtTransportOptions().hasKey(CONST_LT_TRANSPORT_WSS))
        GTEST_SKIP() << "Needs a build with the TLS channel";

    const auto cap = firstCapability(populateDiscoveredDevice({makeDeviceService(CONST_LT_WSS_SERVICE_NAME, 7415),
                                                               makeDeviceService(CONST_LT_SERVICE_NAME, 7414),
                                                               makeDeviceService(CONST_LT_WS_SERVICE_NAME, 7414)}));

    // In the order of the types, whatever the order discovered
    const auto options = cap.getAvailableTransportOptions();
    ASSERT_EQ(options.getKeyList(), List<IString>(CONST_LT_TRANSPORT_WS, CONST_LT_TRANSPORT_WSS));
    ASSERT_EQ(options.get(CONST_LT_TRANSPORT_WS).getPort(), 7414);
    ASSERT_EQ(options.get(CONST_LT_TRANSPORT_WSS).getPort(), 7415);
    ASSERT_EQ(cap.getPort(), 7414);
}

TEST_F(WebsocketStreamingClientModuleTest, PopulateDiscoveredDeviceUsesAddressesAndPropertiesOfDefaultService)
{
    if (!DefaultLtTransportOptions().hasKey(CONST_LT_TRANSPORT_WSS))
        GTEST_SKIP() << "Needs a build with the TLS channel";

    const std::unordered_map<std::string, std::string> identity{{"manufacturer", "Man"}, {"serialNumber", "Serial"}};
    auto wsProperties = identity;
    wsProperties["path"] = "/ws";
    auto wssProperties = identity;
    wssProperties["path"] = "/wss";
    wssProperties["onlyWss"] = "yes";

    const auto info = populateDiscoveredDevice(
        {makeDiscoveredDevice(CONST_LT_WSS_SERVICE_NAME, 7415, {"192.168.1.10", "172.16.0.9"}, {}, wssProperties),
         makeDiscoveredDevice(CONST_LT_WS_SERVICE_NAME, 7414, {"192.168.1.10", "10.0.0.5"}, {}, wsProperties)});
    const auto cap = firstCapability(info);

    const auto asSet = [](const ListPtr<IString>& list) { return std::set<std::string>(list.begin(), list.end()); };
    ASSERT_EQ(asSet(cap.getConnectionStrings()), (std::set<std::string>{"daq.lt://192.168.1.10:7414/ws", "daq.lt://10.0.0.5:7414/ws"}));
    ASSERT_EQ(asSet(cap.getAddresses()), (std::set<std::string>{"192.168.1.10", "10.0.0.5"}));
    ASSERT_EQ(info.getPropertyValue("onlyWss"), "yes");
}

TEST_F(WebsocketStreamingClientModuleTest, PopulateDiscoveredDeviceWithoutServicesIsNotListed)
{
    ASSERT_FALSE(populateDiscoveredDevice(DiscoveredServices{}).assigned());
}

#else

TEST_F(WebsocketStreamingClientModuleTest, PopulateDiscoveredDeviceLtService)
{
    const auto info = populateDiscoveredDevice(makeDiscoveredDevice(CONST_LT_SERVICE_NAME, 7425));
    const auto cap = firstCapability(info);

    ASSERT_EQ(cap.getProtocolId(), CONST_LT_STREAMING_ID);
    ASSERT_EQ(cap.getProtocolName(), CONST_LT_STREAMING_ID);
    ASSERT_EQ(cap.getPrefix(), CONST_LT_STREAMING_PREFIX);
    ASSERT_EQ(cap.getProtocolType(), ProtocolType::Streaming);
    ASSERT_EQ(cap.getConnectionType(), "TCP/IP");
    ASSERT_EQ(cap.getPort(), 7425);
    ASSERT_EQ(info.getDeviceType().getId(), CONST_LT_STREAMING_ID);
}

TEST_F(WebsocketStreamingClientModuleTest, PopulateDiscoveredDeviceLegacyWsService)
{
    const auto info = populateDiscoveredDevice(makeDiscoveredDevice(CONST_WS_SERVICE_NAME, 7425));
    const auto cap = firstCapability(info);

    ASSERT_EQ(cap.getProtocolId(), CONST_LT_STREAMING_ID);
    ASSERT_EQ(cap.getProtocolName(), CONST_LT_STREAMING_ID);
    ASSERT_EQ(cap.getPrefix(), CONST_LT_STREAMING_PREFIX);
    ASSERT_EQ(cap.getProtocolType(), ProtocolType::Streaming);
    ASSERT_EQ(cap.getConnectionType(), "TCP/IP");
    ASSERT_EQ(cap.getPort(), 7425);
    ASSERT_EQ(info.getDeviceType().getId(), CONST_LT_STREAMING_ID);
}

#endif

TEST_F(WebsocketStreamingClientModuleTest, CompleteServerCapabilityDefaultPort)
{
    auto module = CreateModule();

    auto target = ServerCapability(CONST_LT_STREAMING_ID, CONST_LT_STREAMING_ID, ProtocolType::Streaming);
    target.setPrefix(CONST_LT_STREAMING_PREFIX);
    ASSERT_TRUE(completeServerCapability(module, makeSourceCapability(), target));
    ASSERT_EQ(target.getPort(), DEFAULT_WS_STREAMING_PORT);
}

TEST_F(WebsocketStreamingClientModuleTest, CompleteServerCapabilityBuildsString)
{
    auto module = CreateModule();

    auto target = ServerCapability(CONST_LT_STREAMING_ID, CONST_LT_STREAMING_ID, ProtocolType::Streaming);
    target.setPrefix(CONST_LT_STREAMING_PREFIX);
    target.setPort(7435);

    ASSERT_TRUE(completeServerCapability(module, makeSourceCapability("192.168.1.10", "daq.opcua"), target));

    ASSERT_EQ(target.getConnectionString(), "daq.lt://192.168.1.10:7435");
    ASSERT_EQ(target.getAddresses().getCount(), 1u);
    ASSERT_EQ(target.getAddresses()[0], "192.168.1.10");
}

#ifndef DAQMODULES_LT_STREAMING_SDK_3_40

TEST_F(WebsocketStreamingClientModuleTest, CompleteServerCapabilityDropsUnknownOptions)
{
    auto module = CreateModule();

    // An option of a newer server comes first; the port is then the one of the first option the client knows
    auto options = Dict<IString, ITransportOption>();
    options.set("future", TransportOptionBuilder("future").setPort(7500).build());
    options.set(CONST_LT_TRANSPORT_WS, TransportOptionBuilder(CONST_LT_TRANSPORT_WS).setPort(7501).build());

    auto target = ServerCapability(CONST_LT_STREAMING_ID, CONST_LT_STREAMING_ID, ProtocolType::Streaming);
    target.setPrefix(CONST_LT_STREAMING_PREFIX);
    target.setAvailableTransportOptions(options);

    ASSERT_TRUE(completeServerCapability(module, makeSourceCapability("192.168.1.10", "daq.opcua"), target));

    const auto completed = target.getAvailableTransportOptions();
    ASSERT_EQ(completed.getCount(), 1u);
    ASSERT_TRUE(completed.hasKey(CONST_LT_TRANSPORT_WS));
    ASSERT_EQ(target.getPort(), 7501);
    ASSERT_EQ(target.getConnectionString(), "daq.lt://192.168.1.10:7501");
}

TEST_F(WebsocketStreamingClientModuleTest, CompleteServerCapabilityListsOptionsInTypeOrder)
{
    if (!DefaultLtTransportOptions().hasKey(CONST_LT_TRANSPORT_WSS))
        GTEST_SKIP() << "Needs a build with the TLS channel";

    auto module = CreateModule();

    auto options = Dict<IString, ITransportOption>();
    options.set(CONST_LT_TRANSPORT_WSS, TransportOptionBuilder(CONST_LT_TRANSPORT_WSS).setPort(7502).build());
    options.set(CONST_LT_TRANSPORT_WS, TransportOptionBuilder(CONST_LT_TRANSPORT_WS).setPort(7501).build());

    auto target = ServerCapability(CONST_LT_STREAMING_ID, CONST_LT_STREAMING_ID, ProtocolType::Streaming);
    target.setPrefix(CONST_LT_STREAMING_PREFIX);
    target.setAvailableTransportOptions(options);

    ASSERT_TRUE(completeServerCapability(module, makeSourceCapability("192.168.1.10", "daq.opcua"), target));

    ASSERT_EQ(target.getAvailableTransportOptions().getKeyList(), List<IString>(CONST_LT_TRANSPORT_WS, CONST_LT_TRANSPORT_WSS));
    ASSERT_EQ(target.getPort(), 7501);
    ASSERT_EQ(target.getConnectionString(), "daq.lt://192.168.1.10:7501");
}

TEST_F(WebsocketStreamingClientModuleTest, CompleteServerCapabilityWithoutSupportedOptionHasNoAddresses)
{
    auto module = CreateModule();

    auto options = Dict<IString, ITransportOption>();
    options.set("future", TransportOptionBuilder("future").setPort(7500).build());

    auto target = ServerCapability(CONST_LT_STREAMING_ID, CONST_LT_STREAMING_ID, ProtocolType::Streaming);
    target.setPrefix(CONST_LT_STREAMING_PREFIX);
    target.setAvailableTransportOptions(options);

    ASSERT_TRUE(completeServerCapability(module, makeSourceCapability(), target));
    ASSERT_EQ(target.getAddresses().getCount(), 0u);
}

TEST_F(WebsocketStreamingClientModuleTest, CompleteServerCapabilityReusesStringOnlyAtSamePort)
{
    auto module = CreateModule();

    // The source is the connection info of a device connected over LT at 7414; a string built anew carries the path
    const auto source = makeSourceCapability("192.168.1.10", CONST_LT_STREAMING_PREFIX, 7414);
    const auto ltTarget = [](const std::string& optionId, Int port)
    {
        auto options = Dict<IString, ITransportOption>();
        options.set(optionId, TransportOptionBuilder(optionId).setPort(port).build());

        auto target = ServerCapability(CONST_LT_STREAMING_ID, CONST_LT_STREAMING_ID, ProtocolType::Streaming);
        target.setPrefix(CONST_LT_STREAMING_PREFIX);
        target.setAvailableTransportOptions(options);
        target.addProperty(StringProperty("Path", "/lt"));
        return target;
    };

    auto samePort = ltTarget(CONST_LT_TRANSPORT_WS, 7414);
    ASSERT_TRUE(completeServerCapability(module, source, samePort));
    ASSERT_EQ(samePort.getConnectionString(), "daq.lt://192.168.1.10:7414");

    auto otherPort = ltTarget(CONST_LT_TRANSPORT_WS, 7415);
    ASSERT_TRUE(completeServerCapability(module, source, otherPort));
    ASSERT_EQ(otherPort.getConnectionString(), "daq.lt://192.168.1.10:7415/lt");
}

TEST_F(WebsocketStreamingClientModuleTest, PopulateDiscoveredDeviceUnknownServiceIsNotListed)
{
    ASSERT_FALSE(populateDiscoveredDevice(makeDiscoveredDevice("_streaming-xx._tcp.local.")).assigned());
}

#else

TEST_F(WebsocketStreamingClientModuleTest, PopulateDiscoveredDeviceUnknownServiceThrows)
{
    ASSERT_THROW(populateDiscoveredDevice(makeDiscoveredDevice("_streaming-xx._tcp.local.")), InvalidParameterException);
}

#endif

TEST_F(WebsocketStreamingClientModuleTest, PopulateDiscoveredDeviceConnectionStrings)
{
    const auto info = populateDiscoveredDevice(makeDiscoveredDevice(CONST_LT_SERVICE_NAME,
                                                                    7425,
                                                                    {"192.168.1.10", "192.168.1.11"},
                                                                    {"[fe80::1]"},
                                                                    {{"path", "/foo"}}));
    const auto cap = firstCapability(info);

    const auto connectionStrings = cap.getConnectionStrings();
    ASSERT_EQ(connectionStrings.getCount(), 3u);
    ASSERT_EQ(cap.getAddresses().getCount(), 3u);

    std::vector<std::string> actual;
    for (const auto& connectionString : connectionStrings)
        actual.push_back(connectionString.toStdString());
    std::sort(actual.begin(), actual.end());

    const std::vector<std::string> expected{"daq.lt://192.168.1.10:7425/foo",
                                            "daq.lt://192.168.1.11:7425/foo",
                                            "daq.lt://[fe80::1]:7425/foo"};
    ASSERT_EQ(actual, expected);

    for (const auto& addressInfo : cap.getAddressInfo())
    {
        ASSERT_EQ(addressInfo.getReachabilityStatus(), AddressReachabilityStatus::Unknown);
        const std::string address = addressInfo.getAddress().toStdString();
        ASSERT_EQ(addressInfo.getType(), address.front() == '[' ? "IPv6" : "IPv4");
    }
}

TEST_F(WebsocketStreamingClientModuleTest, PopulateDiscoveredDeviceDefaultsPath)
{
    const auto cap = firstCapability(populateDiscoveredDevice(makeDiscoveredDevice(CONST_LT_SERVICE_NAME, 7425)));
    ASSERT_EQ(cap.getConnectionStrings()[0], "daq.lt://192.168.1.10:7425/");
}

TEST_F(WebsocketStreamingClientModuleTest, CreateUrlConnectionString)
{
    ASSERT_EQ(createUrlConnectionString("192.168.1.10", 7425, "/"), "daq.lt://192.168.1.10:7425/");
    ASSERT_EQ(createUrlConnectionString("192.168.1.10", 7425, ""), "daq.lt://192.168.1.10:7425");
}

TEST_F(WebsocketStreamingClientModuleTest, CreateUrlConnectionStringIpv6)
{
    ASSERT_EQ(createUrlConnectionString("[::1]", 7425, "/"), "daq.lt://[::1]:7425/");
}

TEST_F(WebsocketStreamingClientModuleTest, CompleteServerCapabilityAcceptsOnlyLtId)
{
    auto module = CreateModule();

    auto target = ServerCapability(CONST_LT_STREAMING_ID, CONST_LT_STREAMING_ID, ProtocolType::Streaming);
    ASSERT_TRUE(completeServerCapability(module, makeSourceCapability(), target));

    auto foreign = ServerCapability("OpenDAQOPCUA", "OpenDAQOPCUA", ProtocolType::Configuration);
    ASSERT_FALSE(completeServerCapability(module, makeSourceCapability(), foreign));
}

TEST_F(WebsocketStreamingClientModuleTest, ConstantsMatchPublicIds)
{
    ASSERT_EQ(WsStreaming::createType().getId(), CONST_LT_STREAMING_ID);
    ASSERT_EQ(WsStreaming::createType().getConnectionStringPrefix(), CONST_LT_STREAMING_PREFIX);

    const auto deviceTypes = CreateModule().getAvailableDeviceTypes();
    ASSERT_EQ(deviceTypes.get(CONST_LT_STREAMING_ID).getConnectionStringPrefix(), CONST_LT_STREAMING_PREFIX);
}
