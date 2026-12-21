#pragma once

#include <testutils/testutils.h>
#include <websocket_streaming_client_module/module_dll.h>
#include <websocket_streaming_client_module/version.h>
#include <websocket_streaming_client_module/websocket_streaming_client_module_impl.h>
#include <websocket_streaming/constants.h>
#ifndef DAQMODULES_LT_STREAMING_SDK_3_40
#include <websocket_streaming/lt_transport_options.h>
#endif
#include <websocket_streaming/ws_streaming.h>

#include <opendaq/module_ptr.h>
#include <coretypes/common.h>

#include <algorithm>
#include <string>
#include <vector>

#include <opendaq/context_factory.h>
#include <opendaq/device_info_factory.h>
#include <opendaq/address_info_factory.h>
#include <coreobjects/property_factory.h>
#include <coreobjects/property_object_factory.h>

using namespace daq;
using namespace daq::websocket_streaming;
using namespace daq::modules::websocket_streaming_client_module;

class WebsocketStreamingClientModuleTest : public testing::Test
{
protected:
    using ConnectionParameters = WebsocketStreamingClientModule::ConnectionParameters;

#ifdef DAQMODULES_LT_STREAMING_SDK_3_40
    static StringPtr formConnectionString(const StringPtr& connectionString,
                                          const PropertyObjectPtr& config,
                                          ConnectionParameters* outParams = nullptr)
    {
        return WebsocketStreamingClientModule::formConnectionString(connectionString, config, outParams);
    }
#else
    static StringPtr formConnectionString(const StringPtr& connectionString, Int port, ConnectionParameters* outParams = nullptr)
    {
        return WebsocketStreamingClientModule::formConnectionString(connectionString, port, outParams);
    }

    // The parameters of a streaming connection over the option at the port
    static ConnectionParamsPtr streamingParams(const ModulePtr& module,
                                               const StringPtr& connectionString,
                                               const TransportOptionPtr& option,
                                               const PropertyObjectPtr& config = nullptr,
                                               bool portExplicit = false)
    {
        return ConnectionParamsBuilder()
            .setComponentType(module.getAvailableStreamingTypes().get(CONST_LT_STREAMING_ID))
            .setConnectionString(connectionString)
            .setConfig(config)
            .setTransportOption(option)
            .setPortExplicit(portExplicit)
            .build();
    }
#endif

    // For the parsing checks that hold on both SDK versions
    static StringPtr parseConnectionString(const StringPtr& connectionString, ConnectionParameters* outParams = nullptr)
    {
#ifdef DAQMODULES_LT_STREAMING_SDK_3_40
        return WebsocketStreamingClientModule::formConnectionString(connectionString, nullptr, outParams);
#else
        return WebsocketStreamingClientModule::formConnectionString(connectionString, DEFAULT_WS_STREAMING_PORT, outParams);
#endif
    }

    static StringPtr createUrlConnectionString(const StringPtr& host, const IntegerPtr& port, const StringPtr& path)
    {
        return WebsocketStreamingClientModule::createUrlConnectionString(host, port, path);
    }

    static bool acceptsConnectionParameters(const ModulePtr& module, const StringPtr& connectionString, const PropertyObjectPtr& config)
    {
        return reinterpret_cast<WebsocketStreamingClientModule*>(module.getObject())->acceptsConnectionParameters(connectionString, config);
    }

    static bool acceptsStreamingConnectionParameters(const ModulePtr& module, const StringPtr& connectionString, const PropertyObjectPtr& config)
    {
        return reinterpret_cast<WebsocketStreamingClientModule*>(module.getObject())->acceptsStreamingConnectionParameters(connectionString, config);
    }

    using DiscoveredServices = std::vector<discovery::MdnsDiscoveredDevice>;

    static DeviceInfoPtr populateDiscoveredDevice(const discovery::MdnsDiscoveredDevice& discoveredDevice)
    {
#ifdef DAQMODULES_LT_STREAMING_SDK_3_40
        return WebsocketStreamingClientModule::populateDiscoveredDevice(discoveredDevice);
#else
        return populateDiscoveredDevice(DiscoveredServices{discoveredDevice});
#endif
    }

#ifndef DAQMODULES_LT_STREAMING_SDK_3_40
    // The services are of one device
    static DeviceInfoPtr populateDiscoveredDevice(const DiscoveredServices& services)
    {
        const auto groups = discovery::DiscoveryClient::groupMdnsServices(services);
        EXPECT_LE(groups.size(), 1u);
        return WebsocketStreamingClientModule::populateDiscoveredDevice(groups.empty() ? discovery::MdnsDiscoveredServiceGroup{} : groups[0]);
    }
#endif

    static bool isSupportedServiceName(const std::string& serviceName)
    {
        return WebsocketStreamingClientModule::isSupportedServiceName(serviceName);
    }

    static discovery::MdnsDiscoveredDevice makeDeviceService(const std::string& serviceName,
                                                             uint32_t servicePort,
                                                             const std::string& serialNumber = "Serial")
    {
        return makeDiscoveredDevice(serviceName, servicePort, {"192.168.1.10"}, {}, {{"manufacturer", "Man"}, {"serialNumber", serialNumber}});
    }

    static Bool completeServerCapability(const ModulePtr& module,
                                         const ServerCapabilityPtr& source,
                                         const ServerCapabilityConfigPtr& target)
    {
        return module.completeServerCapability(source, target);
    }

    static discovery::MdnsDiscoveredDevice makeDiscoveredDevice(const std::string& serviceName,
                                                                uint32_t servicePort = 7414,
                                                                const std::unordered_set<std::string>& ipv4 = {"192.168.1.10"},
                                                                const std::unordered_set<std::string>& ipv6 = {},
                                                                const std::unordered_map<std::string, std::string>& properties = {})
    {
        discovery::MdnsDiscoveredDevice device{};
        device.serviceName = serviceName;
        device.servicePort = servicePort;
        device.ipv4Addresses = ipv4;
        device.ipv6Addresses = ipv6;
        device.properties = properties;
        return device;
    }

    static ServerCapabilityPtr firstCapability(const DeviceInfoPtr& info)
    {
        const auto caps = info.getServerCapabilities();
        EXPECT_EQ(caps.getCount(), 1u);
        return caps[0];
    }

    static ServerCapabilityConfigPtr makeSourceCapability(const std::string& address = "192.168.1.10",
                                                          const std::string& prefix = "daq.opcua",
                                                          int port = 4840)
    {
        auto source = ServerCapability("OpenDAQOPCUA", "OpenDAQOPCUA", ProtocolType::Configuration);
        source.setConnectionType("TCP/IP");
        source.setPrefix(String(prefix));
        source.addAddress(String(address));
        source.addAddressInfo(AddressInfoBuilder()
                                  .setAddress(String(address))
                                  .setReachabilityStatus(AddressReachabilityStatus::Reachable)
                                  .setType("IPv4")
                                  .setConnectionString(String(prefix + "://" + address + ":" + std::to_string(port)))
                                  .build());
        return source;
    }
};

inline ModulePtr CreateModule()
{
    ModulePtr module;
    createModule(&module, NullContext());
    return module;
}
