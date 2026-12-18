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
#include <mutex>
#include <regex>
#include <string>
#include <utility>
#include "boost/algorithm/string/replace.hpp"
#include "websocket_streaming/constants.h"

#include <coretypes/version_info_factory.h>
#include <opendaq/streaming_type_factory.h>
#include <opendaq/device_type_factory.h>
#include <opendaq/address_info_factory.h>
#ifndef DAQMODULES_LT_STREAMING_SDK_3_40
#include <opendaq/connection_string_config.h>
#endif

#ifndef DAQMODULES_LT_STREAMING_SDK_3_40
#include <websocket_streaming/lt_transport_options.h>
#endif
#include <websocket_streaming/ws_streaming.h>
#include <websocket_streaming/ws_streaming_device.h>

#include <websocket_streaming_client_module/common.h>
#include <websocket_streaming_client_module/version.h>
#include <websocket_streaming_client_module/websocket_streaming_client_module_impl.h>

BEGIN_NAMESPACE_OPENDAQ_WEBSOCKET_STREAMING_CLIENT_MODULE

static const std::regex RegexIpv6Hostname(R"(^(.+://)?(\[[a-fA-F0-9:]+(?:\%[a-zA-Z0-9_\.-~]+)?\])(?::(\d+))?(/.*)?$)");
static const std::regex RegexIpv4Hostname(R"(^(.+://)?([^:/\s]+)(?::(\d+))?(/.*)?$)");

using namespace discovery;
using namespace websocket_streaming;

#ifndef DAQMODULES_LT_STREAMING_SDK_3_40

namespace
{

// A Port changed in the config comes first, and must not differ from a port set in the transport config.
Int ConnectionPort(const ConnectionParamsPtr& params,
                   const PropertyObjectPtr& config,
                   const TransportOptionPtr& option,
                   [[maybe_unused]] const LoggerComponentPtr& loggerComponent)
{
    const Int configPort = config.getPropertyValue(PROPERTY_WS_STREAMING_PORT_CLIENT);
    if (configPort != DEFAULT_WS_STREAMING_PORT)
    {
        const StringPtr connectionString = params.getConnectionString();
        if (params.getPortExplicit() && configPort != option.getPort())
        {
            DAQ_THROW_EXCEPTION(InvalidParameterException,
                                R"(Config property "Port" of "{}" is {}, but the transport config sets port {}, set only the latter)",
                                connectionString,
                                configPort,
                                option.getPort());
        }

        LOG_D(R"(Connecting to "{}" at port {} set by the deprecated "Port" config property (port of the transport option: {}))",
              connectionString,
              configPort,
              option.getPort());
        return configPort;
    }
    return option.getPort();
}

bool IsTlsTransport(const StringPtr& id)
{
    return id == CONST_LT_TRANSPORT_WSS;
}

TransportOptionPtr ConnectedTransportOption(const TransportOptionPtr& option, Int port)
{
    return TransportOptionBuilderCopy(option).setPort(port).build();
}

// The announced options this build of the client can connect over, in the order of its types
DictPtr<IString, ITransportOption> SupportedTransportOptions(const DictPtr<IString, ITransportOption>& announced)
{
    auto supported = Dict<IString, ITransportOption>();
    for (const auto& [id, _] : DefaultLtTransportOptions())
    {
        if (announced.hasKey(id))
            supported.set(id, announced.get(id));
    }

    return supported;
}

// The service of a device that announces the transport; the legacy services are the ws channel of a server without an lt-ws one
const MdnsDiscoveredDevice* FindTransportService(const std::vector<MdnsDiscoveredDevice>& services, const StringPtr& transportId)
{
    const auto serviceNames = transportId == CONST_LT_TRANSPORT_WSS
                                  ? std::vector<std::string>{CONST_LT_WSS_SERVICE_NAME}
                                  : std::vector<std::string>{CONST_LT_WS_SERVICE_NAME, CONST_LT_SERVICE_NAME, CONST_WS_SERVICE_NAME};
    for (const auto& serviceName : serviceNames)
    {
        const auto service = std::find_if(services.begin(),
                                          services.end(),
                                          [&serviceName](const MdnsDiscoveredDevice& s) { return s.serviceName == serviceName; });
        if (service != services.end())
            return &*service;
    }

    return nullptr;
}

// The announced options this build of the client knows, in the order of its types
DictPtr<IString, ITransportOption> DiscoveredTransportOptions(const std::vector<MdnsDiscoveredDevice>& services)
{
    auto options = Dict<IString, ITransportOption>();
    for (const auto& [id, _] : DefaultLtTransportOptions())
    {
        if (const auto service = FindTransportService(services, id))
            options.set(id, LtTransportOption(id, service->servicePort));
    }

    return options;
}

// The service of the default transport with the properties of all services; on a conflict the default service has its way
MdnsDiscoveredDevice CommonService(const MdnsDiscoveredServiceGroup& group, const MdnsDiscoveredDevice& defaultService)
{
    auto common = defaultService;
    for (const auto& service : group.services)
        common.properties.insert(service.properties.begin(), service.properties.end());
    return common;
}

}

#endif

WebsocketStreamingClientModule::WebsocketStreamingClientModule(ContextPtr context)
    : Module(
        "OpenDAQWebsocketClientModule",
        daq::VersionInfo(
            WS_STREAM_CL_MODULE_MAJOR_VERSION,
            WS_STREAM_CL_MODULE_MINOR_VERSION,
            WS_STREAM_CL_MODULE_PATCH_VERSION),
        std::move(context),
        "OpenDAQWebsocketClientModule")
    , deviceIndex(0)
    , discoveryClient({CONST_SERVICE_CAPABILITY})
{
    auto serviceNames = List<IString>();
    for (const auto& serviceName : {CONST_LT_WS_SERVICE_NAME, CONST_LT_WSS_SERVICE_NAME, CONST_LT_SERVICE_NAME, CONST_WS_SERVICE_NAME})
    {
        if (isSupportedServiceName(serviceName))
            serviceNames.pushBack(serviceName);
    }
    discoveryClient.initMdnsClient(serviceNames);
    loggerComponent = this->context.getLogger().getOrAddComponent("StreamingLTClient");
}

ListPtr<IDeviceInfo> WebsocketStreamingClientModule::onGetAvailableDevices()
{
    auto availableDevices = List<IDeviceInfo>();
#ifdef DAQMODULES_LT_STREAMING_SDK_3_40
    for (const auto& device : discoveryClient.discoverMdnsDevices())
    {
        if (!isSupportedServiceName(device.serviceName))
        {
            LOG_D("Ignoring discovered service \"{}\": not supported by this module", device.serviceName)
            continue;
        }

        availableDevices.pushBack(populateDiscoveredDevice(device));
    }
#else
    for (const auto& group : discoveryClient.discoverMdnsServiceGroups())
    {
        if (const auto info = populateDiscoveredDevice(group); info.assigned())
            availableDevices.pushBack(info);
    }
#endif
    return availableDevices;
}

DictPtr<IString, IDeviceType> WebsocketStreamingClientModule::onGetAvailableDeviceTypes()
{
    auto result = Dict<IString, IDeviceType>();

    const auto websocketDeviceType = WsStreamingDevice::createNewType();
    const auto oldWebsocketDeviceType = WsStreamingDevice::createOldType();

    result.set(websocketDeviceType.getId(), websocketDeviceType);
    result.set(oldWebsocketDeviceType.getId(), oldWebsocketDeviceType);

    return result;
}

DictPtr<IString, IStreamingType> WebsocketStreamingClientModule::onGetAvailableStreamingTypes()
{
    auto result = Dict<IString, IStreamingType>();

    auto websocketStreamingType = WsStreaming::createType();
    result.set(websocketStreamingType.getId(), websocketStreamingType);

    return result;
}

#ifdef DAQMODULES_LT_STREAMING_SDK_3_40

DevicePtr WebsocketStreamingClientModule::onCreateDevice(const StringPtr& connectionString,
                                                         const ComponentPtr& parent,
                                                         const PropertyObjectPtr& config)
{

#else

DevicePtr WebsocketStreamingClientModule::onCreateDevice(const StringPtr& /*connectionString*/,
                                                         const ComponentPtr& /*parent*/,
                                                         const PropertyObjectPtr& /*config*/)
{
    DAQ_THROW_EXCEPTION(NotImplementedException, "The LT client requires a transport option. Use createDevice2 to pass it.");
}

DevicePtr WebsocketStreamingClientModule::onCreateDevice2(const ComponentPtr& parent, const ConnectionParamsPtr& params)
{
    const TransportOptionPtr transportOption = params.getTransportOption();
    if (!transportOption.assigned())
        return Module::onCreateDevice2(parent, params);

    const StringPtr connectionString = params.getConnectionString();
    const PropertyObjectPtr config = params.getConfig();

#endif

    if (!connectionString.assigned())
        DAQ_THROW_EXCEPTION(ArgumentNullException);

    if (!acceptsConnectionParameters(connectionString, config))
        DAQ_THROW_EXCEPTION(InvalidParameterException);

    if (!context.assigned())
        DAQ_THROW_EXCEPTION(InvalidParameterException, "Context is not available.");

    // We don't create any streaming objects here since the
    // internal streaming object is always created within the device

    PropertyObjectPtr deviceConfig = config;
    if (!deviceConfig.assigned())
        deviceConfig = WsStreamingDevice::createDefaultConfig();

    ConnectionParameters parsed;
#ifdef DAQMODULES_LT_STREAMING_SDK_3_40
    const StringPtr deviceConnectionString = formConnectionString(connectionString, deviceConfig, &parsed);
    const StringPtr connectedString = deviceConnectionString;
    const Int port = parsed.port;
    const bool secure = false;
#else
    // The device keeps the connection string it is added with; the connection info names the port it is connected to
    const Int port = ConnectionPort(params, deviceConfig, transportOption, loggerComponent);
    const StringPtr connectedString = formConnectionString(connectionString, port, &parsed);
    const StringPtr deviceConnectionString = formNewStyleConnectionString(connectionString);
    const bool secure = IsTlsTransport(transportOption.getId());
#endif

    std::scoped_lock lock(sync);

    std::string localId = fmt::format("websocket_pseudo_device{}", deviceIndex++);
    auto deviceType = WsStreamingDevice::createNewType();
    checkErrorInfo(deviceType.asPtr<IComponentTypePrivate>()->setModuleInfo(moduleInfo));
    auto device = createWithImplementation<IDevice, WsStreamingDevice>(
        context, parent, localId, deviceConnectionString, deviceType, String(parsed.host), port, String(parsed.path), secure);

    // Set the connection info for the device
    const auto wsStreamingType = WsStreaming::createType();

    ServerCapabilityConfigPtr connectionInfo = device.getInfo().getConfigurationConnectionInfo();
    connectionInfo.setProtocolId(wsStreamingType.getId());
    connectionInfo.setProtocolName(wsStreamingType.getId());
    connectionInfo.setProtocolType(ProtocolType::Streaming);
    connectionInfo.setConnectionType("TCP/IP");
    connectionInfo.addAddress(parsed.host);
    connectionInfo.setPrefix(wsStreamingType.getConnectionStringPrefix());
    connectionInfo.setConnectionString(connectedString);

#ifdef DAQMODULES_LT_STREAMING_SDK_3_40
    connectionInfo.setPort(parsed.port);
#else
    // Only the option the connection uses, at the port it is connected to
    auto connectedOptions = Dict<IString, ITransportOption>();
    connectedOptions.set(transportOption.getId(), ConnectedTransportOption(transportOption, port));
    connectionInfo.setAvailableTransportOptions(connectedOptions);
#endif

    return device;
}

bool WebsocketStreamingClientModule::acceptsConnectionParameters(const StringPtr& connectionString, const PropertyObjectPtr& /*config*/)
{
    std::string connStr = connectionString;
    const auto deviceTypes = onGetAvailableDeviceTypes();
    for (const auto& [_, deviceType] : deviceTypes)
    {
        if (connStr.find(deviceType.getConnectionStringPrefix().toStdString() + "://") == 0)
            return true;
    }
    return false;
}

bool WebsocketStreamingClientModule::acceptsStreamingConnectionParameters(const StringPtr& connectionString, const PropertyObjectPtr& config)
{
    if (connectionString.assigned() && connectionString.getLength() > 0)
    {
        return acceptsConnectionParameters(connectionString, config);
    }
    return false;
}

#ifdef DAQMODULES_LT_STREAMING_SDK_3_40

StreamingPtr WebsocketStreamingClientModule::onCreateStreaming(const StringPtr& connectionString, const PropertyObjectPtr& config)
{

#else

StreamingPtr WebsocketStreamingClientModule::onCreateStreaming(const StringPtr& /*connectionString*/, const PropertyObjectPtr& /*config*/)
{
    DAQ_THROW_EXCEPTION(NotImplementedException, "The LT client requires a transport option. Use createStreaming2 to pass it.");
}

StreamingPtr WebsocketStreamingClientModule::onCreateStreaming2(const ConnectionParamsPtr& params)
{
    const TransportOptionPtr transportOption = params.getTransportOption();
    if (!transportOption.assigned())
        return Module::onCreateStreaming2(params);

    const StringPtr connectionString = params.getConnectionString();
    const PropertyObjectPtr config = params.getConfig();

#endif

    if (!connectionString.assigned())
        DAQ_THROW_EXCEPTION(ArgumentNullException);

    if (!acceptsStreamingConnectionParameters(connectionString, config))
        DAQ_THROW_EXCEPTION(InvalidParameterException);

    PropertyObjectPtr streamingConfig = config;
    if (!streamingConfig.assigned())
        streamingConfig = WsStreaming::createDefaultConfig();

    ConnectionParameters parsed;
#ifdef DAQMODULES_LT_STREAMING_SDK_3_40
    const StringPtr streamingConnectionString = formConnectionString(connectionString, streamingConfig, &parsed);
    const Int port = parsed.port;
    const bool secure = false;
#else
    const Int port = ConnectionPort(params, streamingConfig, transportOption, loggerComponent);
    formConnectionString(connectionString, port, &parsed);
    const StringPtr streamingConnectionString = connectionString;
    const bool secure = IsTlsTransport(transportOption.getId());
#endif
    auto streaming = createWithImplementation<IStreaming, WsStreaming>(
        streamingConnectionString, context, String(parsed.host), port, String(parsed.path), secure);
    reinterpret_cast<WsStreaming*>(streaming.getObject())->connect();
    return streaming;
}

Bool WebsocketStreamingClientModule::onCompleteServerCapability(const ServerCapabilityPtr& source, const ServerCapabilityConfigPtr& target)
{
    if (target.getProtocolId() != CONST_LT_STREAMING_ID)
        return false;

    if (source.getConnectionType() != "TCP/IP")
        return false;

    if (!source.getAddresses().assigned() || !source.getAddresses().getCount())
    {
        LOG_W("Source server capability address is not available when filling in missing LT streaming capability information.")
        return false;
    }

    const auto addrInfos = source.getAddressInfo();
    if (!addrInfos.assigned() || !addrInfos.getCount())
    {
        LOG_W("Source server capability addressInfo is not available when filling in missing LT streaming capability information.")
        return false;
    }

#ifndef DAQMODULES_LT_STREAMING_SDK_3_40
    const DictPtr<IString, ITransportOption> announced = target.getAvailableTransportOptions();
    if (announced.assigned() && announced.getCount() > 0)
    {
        const auto supported = SupportedTransportOptions(announced);
        if (supported.getCount() == 0)
        {
            LOG_W("LT server capability lists no transport option this client supports, so it is left without addresses.")
            return true;
        }

        if (supported.getKeyList() != announced.getKeyList())
            target.setAvailableTransportOptions(supported);
    }
#endif

    // The port of the first option when the capability lists options, its own port otherwise
    auto port = target.getPort();
    if (port == -1)
    {
        port = DEFAULT_WS_STREAMING_PORT;
        target.setPort(port);
        LOG_W("LT server capability is missing port. Defaulting to {}", std::to_string(static_cast<uint16_t>(port)))
    }

    const auto path = target.hasProperty("Path") ? target.getPropertyValue("Path") : "";
    const auto targetAddress = target.getAddresses();
    for (const auto& addrInfo : addrInfos)
    {
        const auto address = addrInfo.getAddress();
        if (auto it = std::find(targetAddress.begin(), targetAddress.end(), address); it != targetAddress.end())
            continue;

        const StringPtr sourceConnectionString = addrInfo.getConnectionString();
        StringPtr connectionString;
#ifdef DAQMODULES_LT_STREAMING_SDK_3_40
        if (source.getPrefix() == target.getPrefix())
#else
        // The connection string of the capability names the port of its default option. The string of the
        // connection is taken over only if it names that port too: the connection may use another option.
        if (source.getPrefix() == target.getPrefix() && getAddressPort(sourceConnectionString) == port)
#endif
        {
            connectionString = sourceConnectionString;
        }
        else
        {
            connectionString = createUrlConnectionString(address, port, path);
        }
        const auto targetAddrInfo = AddressInfoBuilder()
                                        .setAddress(address)
                                        .setReachabilityStatus(addrInfo.getReachabilityStatus())
                                        .setType(addrInfo.getType())
                                        .setConnectionString(connectionString)
                                        .build();

        target.addAddressInfo(targetAddrInfo)
              .setConnectionString(connectionString)
              .addAddress(address);
    }

    return true;
}

StringPtr WebsocketStreamingClientModule::createUrlConnectionString(const StringPtr& host,
                                                                    const IntegerPtr& port,
                                                                    const StringPtr& path)
{
    return String(fmt::format("{}://{}:{}{}", CONST_LT_STREAMING_PREFIX, host, port, path));
}

#ifdef DAQMODULES_LT_STREAMING_SDK_3_40
StringPtr WebsocketStreamingClientModule::formConnectionString(const StringPtr& connectionString,
                                                               const PropertyObjectPtr& config,
                                                               ConnectionParameters* outParams)
#else
StringPtr WebsocketStreamingClientModule::formConnectionString(const StringPtr& connectionString,
                                                               Int port,
                                                               ConnectionParameters* outParams)
#endif
{
    std::string urlString = formNewStyleConnectionString(connectionString).toStdString();
    std::smatch match;
    ConnectionParameters localParams;
    if (outParams == nullptr)
        outParams = &localParams;

    bool writePort = true;

    bool parsed = std::regex_search(urlString, match, RegexIpv6Hostname);
    if (!parsed)
    {
        parsed = std::regex_search(urlString, match, RegexIpv4Hostname);
    }

    if (parsed)
    {
        outParams->prefix = match[1];
        outParams->host = match[2];

        if (match[4].matched)
            outParams->path = match[4];

#ifdef DAQMODULES_LT_STREAMING_SDK_3_40
        // The 3.40 core leaves the port in the string and does not put it into the config's Port. The string keeps
        // its form from before: without TLS the scheme is ws://, a default port can be left out.
        if (match[3].matched)
            outParams->port = std::stoi(match[3]);

        bool portFromConfig = false;
        bool portFromConfigIsDefault = false;
        if (outParams->port == 0 && config.assigned())
        {
            if ((portFromConfig = config.hasProperty(PROPERTY_WS_STREAMING_PORT_CLIENT)))
            {
                outParams->port = config.getPropertyValue(PROPERTY_WS_STREAMING_PORT_CLIENT);
                portFromConfigIsDefault = outParams->port == DEFAULT_WS_STREAMING_PORT;
            }
        }
        writePort = match[3].matched || (portFromConfig && !portFromConfigIsDefault);
        if (outParams->port == 0)
            outParams->port = DEFAULT_WS_STREAMING_PORT;
#else
        // The port the connection uses replaces the port of the string; a string without a port gets none
        outParams->port = static_cast<std::uint16_t>(port);
        writePort = match[3].matched;
#endif
    }
    else
    {
        DAQ_THROW_EXCEPTION(InvalidParameterException, "Could not parse connection string: {}", connectionString);
    }

    std::string output = outParams->prefix + outParams->host;
    if (writePort)
        output += ":" + std::to_string(outParams->port);
    if (match[4].matched)
        output += outParams->path;
    return output;
}

StringPtr WebsocketStreamingClientModule::formNewStyleConnectionString(const StringPtr& connectionString)
{
    auto wsConnectionString = connectionString.toStdString();
    boost::replace_all(wsConnectionString, std::string(CONST_WS_STREAMING_PREFIX) + "://", std::string(CONST_LT_STREAMING_PREFIX) + "://");
    return wsConnectionString;
}

#ifdef DAQMODULES_LT_STREAMING_SDK_3_40
DeviceInfoPtr WebsocketStreamingClientModule::populateDiscoveredDevice(const MdnsDiscoveredDevice& discoveredDevice)
{
    if (!isSupportedServiceName(discoveredDevice.serviceName))
    {
        DAQ_THROW_EXCEPTION(InvalidParameterException,
                            "Discovered device service name \"{}\" is not supported by the WebsocketStreamingClientModule.",
                            discoveredDevice.serviceName);
    }

#else
DeviceInfoPtr WebsocketStreamingClientModule::populateDiscoveredDevice(const MdnsDiscoveredServiceGroup& group)
{
    const auto transportOptions = DiscoveredTransportOptions(group.services);
    if (transportOptions.getCount() == 0)
        return nullptr;

    const auto discoveredDevice = CommonService(group, *FindTransportService(group.services, transportOptions.getKeyList()[0]));
#endif
    const StreamingTypePtr streamingType = WsStreaming::createType();
    const DeviceTypePtr deviceType = WsStreamingDevice::createNewType();

    auto cap = ServerCapability(streamingType.getId(), streamingType.getId(), ProtocolType::Streaming);

    auto addAddressInfo = [&cap, &discoveredDevice](const std::unordered_set<std::string>& ipAddresses, const std::string& type)
    {
        for (const auto& ipAddr : ipAddresses)
        {
            auto connectionStr = createUrlConnectionString(
                ipAddr, discoveredDevice.servicePort, discoveredDevice.getPropertyOrDefault("path", "/"));
            cap.addConnectionString(connectionStr);
            cap.addAddress(ipAddr);
            const auto addressInfo = AddressInfoBuilder()
                                         .setAddress(ipAddr)
                                         .setReachabilityStatus(AddressReachabilityStatus::Unknown)
                                         .setType(type)
                                         .setConnectionString(connectionStr)
                                         .build();
            cap.addAddressInfo(addressInfo);
        }
    };

    addAddressInfo(discoveredDevice.ipv4Addresses, "IPv4");
    addAddressInfo(discoveredDevice.ipv6Addresses, "IPv6");

    cap.setConnectionType("TCP/IP");
    cap.setPrefix(streamingType.getConnectionStringPrefix());
    cap.setProtocolVersion(discoveredDevice.getPropertyOrDefault("protocolVersion", ""));
#ifdef DAQMODULES_LT_STREAMING_SDK_3_40
    if (discoveredDevice.servicePort > 0)
        cap.setPort(discoveredDevice.servicePort);
#else
    cap.setAvailableTransportOptions(transportOptions);
#endif

    return populateDiscoveredDeviceInfo(
        DiscoveryClient::populateDiscoveredInfoProperties,
        discoveredDevice,
        cap,
        deviceType);
}

bool WebsocketStreamingClientModule::isSupportedServiceName(const std::string& serviceName)
{
#ifdef DAQMODULES_LT_STREAMING_SDK_3_40
    return serviceName == CONST_LT_SERVICE_NAME || serviceName == CONST_WS_SERVICE_NAME;
#else
    if (serviceName == CONST_LT_WSS_SERVICE_NAME)
        return DefaultLtTransportOptions().hasKey(CONST_LT_TRANSPORT_WSS);

    return serviceName == CONST_LT_WS_SERVICE_NAME || serviceName == CONST_LT_SERVICE_NAME || serviceName == CONST_WS_SERVICE_NAME;
#endif
}

END_NAMESPACE_OPENDAQ_WEBSOCKET_STREAMING_CLIENT_MODULE
