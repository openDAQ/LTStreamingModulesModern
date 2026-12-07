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
#include <map>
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
#include <opendaq/connection_string_utils.h>

#include <websocket_streaming/lt_transport_options.h>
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

namespace
{

// The announced options this build of the client can connect over, in the order of the server
DictPtr<IString, ITransportOption> SupportedTransportOptions(const DictPtr<IString, ITransportOption>& announced)
{
    const auto known = DefaultLtTransportOptions();
    auto supported = Dict<IString, ITransportOption>();
    for (const auto& [id, option] : announced)
    {
        if (known.hasKey(id))
            supported.set(id, option);
    }

    return supported;
}

std::string TransportOfService(const std::string& serviceName)
{
    return serviceName == CONST_LT_WSS_SERVICE_NAME ? CONST_LT_TRANSPORT_WSS : CONST_LT_TRANSPORT_WS;
}

int ServicePreference(const std::string& serviceName)
{
    if (serviceName == CONST_LT_WS_SERVICE_NAME || serviceName == CONST_LT_WSS_SERVICE_NAME)
        return 0;
    if (serviceName == CONST_LT_SERVICE_NAME)
        return 1;
    return 2;
}

// One service per channel, in the order discovered: a new service wins over the legacy ones
void KeepPreferredServicePerChannel(std::vector<MdnsDiscoveredDevice>& services)
{
    std::vector<MdnsDiscoveredDevice> kept;
    for (const auto& service : services)
    {
        const auto sameChannel = std::find_if(kept.begin(),
                                              kept.end(),
                                              [&service](const auto& k)
                                              { return TransportOfService(k.serviceName) == TransportOfService(service.serviceName); });
        if (sameChannel == kept.end())
            kept.push_back(service);
        else if (ServicePreference(service.serviceName) < ServicePreference(sameChannel->serviceName))
            *sameChannel = service;
    }

    services = std::move(kept);
}

}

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
    for (const auto& services : groupByDevice(discoveryClient.discoverMdnsDevices()))
        availableDevices.pushBack(populateDiscoveredDevice(services));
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

DevicePtr WebsocketStreamingClientModule::onCreateDevice(const StringPtr& connectionString,
                                                         const ComponentPtr& parent,
                                                         const PropertyObjectPtr& config)
{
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

    ConnectionParameters params;
    const StringPtr formedConnectionStr = formConnectionString(connectionString, deviceConfig, &params);

    std::scoped_lock lock(sync);

    std::string localId = fmt::format("websocket_pseudo_device{}", deviceIndex++);
    auto deviceType = WsStreamingDevice::createNewType();
    checkErrorInfo(deviceType.asPtr<IComponentTypePrivate>()->setModuleInfo(moduleInfo));
    auto device = createWithImplementation<IDevice, WsStreamingDevice>(context, parent, localId, formedConnectionStr, deviceType, deviceConfig);

    // Set the connection info for the device
    const auto wsStreamingType = WsStreaming::createType();

    ServerCapabilityConfigPtr connectionInfo = device.getInfo().getConfigurationConnectionInfo();
    connectionInfo.setProtocolId(wsStreamingType.getId());
    connectionInfo.setProtocolName(wsStreamingType.getId());
    connectionInfo.setProtocolType(ProtocolType::Streaming);
    connectionInfo.setConnectionType("TCP/IP");
    connectionInfo.addAddress(params.host);
    connectionInfo.setPrefix(wsStreamingType.getConnectionStringPrefix());
    connectionInfo.setConnectionString(formedConnectionStr);

    // Only the option the connection uses, at the port it is connected to; the device has filled in a missing one
    const StringPtr optionId = deviceConfig.getPropertyValue(TransportOptionConfigProperty);
    auto connectedOptions = Dict<IString, ITransportOption>();
    connectedOptions.set(optionId, LtTransportOption(optionId, params.port));
    connectionInfo.setAvailableTransportOptions(connectedOptions);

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

StreamingPtr WebsocketStreamingClientModule::onCreateStreaming(const StringPtr& connectionString, const PropertyObjectPtr& config)
{
    if (!connectionString.assigned())
        DAQ_THROW_EXCEPTION(ArgumentNullException);

    if (!acceptsStreamingConnectionParameters(connectionString, config))
        DAQ_THROW_EXCEPTION(InvalidParameterException);

    PropertyObjectPtr streamingConfig = config;
    if (!streamingConfig.assigned())
        streamingConfig = WsStreaming::createDefaultConfig();

    const StringPtr str = formConnectionString(connectionString, streamingConfig);
    auto streaming = createWithImplementation<IStreaming, WsStreaming>(str, context, streamingConfig);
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

    const DictPtr<IString, ITransportOption> announced = target.getAvailableTransportOptions();
    if (announced.assigned() && announced.getCount() > 0)
    {
        const auto supported = SupportedTransportOptions(announced);
        if (supported.getCount() == 0)
        {
            LOG_W("LT server capability lists no transport option this client supports, so it is left without addresses.")
            return true;
        }

        if (supported.getCount() != announced.getCount())
            target.setAvailableTransportOptions(supported);
    }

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

        // The connection string of the capability names the port of its default option. The string of the
        // connection is taken over only if it names that port too: the connection may use another option.
        const StringPtr sourceConnectionString = addrInfo.getConnectionString();
        StringPtr connectionString;
        if (source.getPrefix() == target.getPrefix() && GetConnectionStringPort(sourceConnectionString) == std::optional<Int>(port))
            connectionString = sourceConnectionString;
        else
            connectionString = createUrlConnectionString(address, port, path);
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

StringPtr WebsocketStreamingClientModule::formConnectionString(const StringPtr& connectionString,
                                                               const PropertyObjectPtr& config,
                                                               ConnectionParameters* outParams)
{
    std::string urlString = formNewStyleConnectionString(connectionString).toStdString();
    std::smatch match;
    ConnectionParameters localParams;
    if (outParams == nullptr)
        outParams = &localParams;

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

        // The port of the string is not the one to connect at: the openDAQ core puts that into the config's Port
        if (config.assigned() && config.hasProperty(PROPERTY_WS_STREAMING_PORT_CLIENT))
            outParams->port = config.getPropertyValue(PROPERTY_WS_STREAMING_PORT_CLIENT);
    }
    else
    {
        DAQ_THROW_EXCEPTION(InvalidParameterException, "Could not parse connection string: {}", connectionString);
    }
    if (outParams->port == 0)
        outParams->port = DEFAULT_WS_STREAMING_PORT;

    // Always written, as ws-streaming would otherwise take its default port for the scheme
    std::string output = outParams->prefix + outParams->host + ":" + std::to_string(outParams->port);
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

// The services of a device with a manufacturer and serial number make one group, the rest a group each
std::vector<WebsocketStreamingClientModule::DiscoveredServices> WebsocketStreamingClientModule::groupByDevice(const DiscoveredServices& services)
{
    std::map<std::string, DiscoveredServices> byDevice;
    std::vector<DiscoveredServices> groups;
    for (const auto& service : services)
    {
        if (!isSupportedServiceName(service.serviceName))
            continue;

        const auto manufacturer = service.getPropertyOrDefault("manufacturer");
        const auto serialNumber = service.getPropertyOrDefault("serialNumber");
        if (manufacturer.empty() || serialNumber.empty())
            groups.push_back({service});
        else
            byDevice[manufacturer + "_" + serialNumber].push_back(service);
    }

    for (auto& [_, deviceServices] : byDevice)
    {
        KeepPreferredServicePerChannel(deviceServices);
        groups.push_back(std::move(deviceServices));
    }

    return groups;
}

DeviceInfoPtr WebsocketStreamingClientModule::populateDiscoveredDevice(const DiscoveredServices& services)
{
    if (services.empty())
        DAQ_THROW_EXCEPTION(InvalidParameterException, "No discovered service to populate the device of");

    for (const auto& service : services)
    {
        if (!isSupportedServiceName(service.serviceName))
        {
            DAQ_THROW_EXCEPTION(InvalidParameterException,
                                "Discovered device service name \"{}\" is not supported by the WebsocketStreamingClientModule.",
                                service.serviceName);
        }
    }

    const auto& discoveredDevice = services.front();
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
    for (const auto& service : services)
        cap.addAvailableTransportOption(LtTransportOption(TransportOfService(service.serviceName), service.servicePort));

    return populateDiscoveredDeviceInfo(
        DiscoveryClient::populateDiscoveredInfoProperties,
        discoveredDevice,
        cap,
        deviceType);
}

bool WebsocketStreamingClientModule::isSupportedServiceName(const std::string& serviceName)
{
    if (serviceName == CONST_LT_WSS_SERVICE_NAME)
        return DefaultLtTransportOptions().hasKey(CONST_LT_TRANSPORT_WSS);

    return serviceName == CONST_LT_WS_SERVICE_NAME || serviceName == CONST_LT_SERVICE_NAME || serviceName == CONST_WS_SERVICE_NAME;
}

END_NAMESPACE_OPENDAQ_WEBSOCKET_STREAMING_CLIENT_MODULE
