/*
 * End-to-end tests for the streaming client against a fake LT peer that mimics devices which
 * do not advertise their time signals ("hidden" domain signals referenced via "relatedSignals"
 * with an abstract table id) and which may drop command-interface requests.
 *
 * The fake peer accepts a WebSocket upgrade on a raw TCP socket (the client only checks the
 * HTTP status line) and then speaks the LT streaming protocol through the ws-streaming
 * library's own low-level peer class, with full control over metadata content, ordering and
 * request handling.
 *
 * Every test runs against both command interfaces a device can offer: in-band JSON-RPC over the
 * streaming WebSocket, and JSON-RPC over HTTP on a port of its own (the digiBOX-WT has only that).
 */

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <numeric>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/read_until.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/streambuf.hpp>
#include <boost/asio/write.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/core/tcp_stream.hpp>
#include <boost/beast/http.hpp>

#include <nlohmann/json.hpp>

#include <ws-streaming/detail/peer.hpp>
#include <ws-streaming/detail/streaming_protocol.hpp>

#include <testutils/testutils.h>
#include <websocket_streaming/constants.h>
#include <websocket_streaming/ws_streaming.h>
#include <websocket_streaming/ws_streaming_server.h>
#include <websocket_streaming_client_module/module_dll.h>

#include <opendaq/context_factory.h>
#include <opendaq/event_packet_params.h>
#include <opendaq/module_ptr.h>
#include <opendaq/opendaq.h>
#include <opendaq/search_filter_factory.h>

using namespace daq;
using namespace std::chrono_literals;

namespace
{

enum class CommandTransport
{
    InBand,  // JSON-RPC requests and responses as metadata of the streaming WebSocket
    Http,    // JSON-RPC over HTTP, one connection per request
};

const char* transportName(CommandTransport transport)
{
    return transport == CommandTransport::InBand ? "InBand" : "Http";
}

// Lets GoogleTest print the transport of a failed test by name
void PrintTo(CommandTransport transport, std::ostream* os)
{
    *os << transportName(transport);
}

class FakeLtPeer
{
    public:

        struct Options
        {
            CommandTransport transport = CommandTransport::InBand;
            bool timeMetadataBeforeValue = true;    // send the time signal's metadata before the value signal's
            bool withholdTimeMetadata = false;      // announce the time signal but send its metadata only once released
            unsigned dropSubscribeRequests = 0;     // leave this many leading value-signal subscribe requests unanswered
                                                    // and without effect (over HTTP: close their connections)
            bool streamData = false;                // stream value-signal data while it is subscribed
            std::chrono::milliseconds requestDelay{0};  // run requests one by one, each this long after the previous
            bool explicitTime = false;              // the time signal carries explicit timestamps instead of a linear rule
            bool rejectValueMetadata = false;       // give the value signal a tick resolution the client rejects
            bool timeSubscribeWithMetadata = false; // first mention the time signal with its metadata, not with the value's subscribe
            std::string relationType = "time";      // "relatedSignals" type of the time signal ("domain" per specification)
            std::optional<std::int64_t> linearStart;  // the time signal's "linear.start"
            bool startInInterpretation = false;     // send the start as an openDAQ server does: also in "interpretation", not in the data
            std::string absoluteReference;          // the time signal's "absoluteReference", if not empty
            std::chrono::milliseconds unsubscribeTakesEffectAfter{0};  // as the T100: answer an unsubscribe at once, run it
                                                                       // this much later, and drop a subscribe until then
            bool statusSignal = false;              // as the T100 and digiBOX: stream a hidden status signal with the value signal
            bool advertisedStatus = false;          // as the HBK 3070: advertise the time signal, a status signal and a second value
                                                    // signal, name their table by the time signal's ID, and send the status value
                                                    // over and over at index 0
        };

        explicit FakeLtPeer(Options options)
            : options(options)
            , acceptor(ioc, boost::asio::ip::tcp::endpoint(
                boost::asio::ip::make_address("127.0.0.1"), 0))
            , httpAcceptor(ioc, boost::asio::ip::tcp::endpoint(
                boost::asio::ip::make_address("127.0.0.1"), 0))
            , dataTimer(ioc)
            , requestTimer(ioc)
            , unsubscribeTimer(ioc)
        {
            if (options.advertisedStatus)
                tableId = timeSignalId;

            acceptor.async_accept(
                [this](const boost::system::error_code& ec, boost::asio::ip::tcp::socket socket)
                {
                    if (ec)
                        return;

                    {
                        std::scoped_lock lock(mutex);
                        ++acceptedConnections;
                    }

                    handleAccept(std::move(socket));
                });

            if (options.transport == CommandTransport::Http)
                acceptHttp();

            thread = std::thread([this] { ioc.run(); });
        }

        ~FakeLtPeer()
        {
            ioc.stop();
            thread.join();
        }

        std::uint16_t port() const
        {
            return acceptor.local_endpoint().port();
        }

        // Counted before the peer answers the WebSocket upgrade, so before the client's connect completes
        unsigned acceptedConnectionCount()
        {
            std::scoped_lock lock(mutex);
            return acceptedConnections;
        }

        unsigned httpRequestCount()
        {
            std::scoped_lock lock(mutex);
            return httpRequests;
        }

        // In-band requests sent to a device that offers only HTTP; it does not answer them
        unsigned wrongTransportRequestCount()
        {
            std::scoped_lock lock(mutex);
            return wrongTransportRequests;
        }

        unsigned subscribeRequestCount()
        {
            std::scoped_lock lock(mutex);
            return valueSubscribeRequests;
        }

        unsigned timeSubscribeRequestCount()
        {
            std::scoped_lock lock(mutex);
            return timeSubscribeRequests;
        }

        unsigned valueUnsubscribeRequestCount()
        {
            std::scoped_lock lock(mutex);
            return valueUnsubscribeRequests;
        }

        // Requests that reached the device, run or not yet
        unsigned receivedRequestCount()
        {
            std::scoped_lock lock(mutex);
            return receivedRequests;
        }

        unsigned timeMetadataCount()
        {
            std::scoped_lock lock(mutex);
            return timeMetadataSent;
        }

        // The sample index at which the latest value-signal stream started (the sample clock runs regardless)
        std::int64_t lastStreamStart()
        {
            std::scoped_lock lock(mutex);
            return lastStreamStartIndex;
        }

        // Advertises the previously hidden time signal in a second 'available' announcement
        void advertiseTimeSignal()
        {
            boost::asio::post(ioc,
                [this]
                {
                    if (peer)
                        peer->send_metadata(0, "available", {{ "signalIds", { timeSignalId } }});
                });
        }

        // Sends the withheld time signal's metadata now, and with every later subscribe of the value signal
        void releaseTimeMetadata()
        {
            boost::asio::post(ioc,
                [this]
                {
                    timeMetadataReleased = true;
                    if (peer)
                        sendTimeMetadata();
                });
        }

    private:

        void handleAccept(boost::asio::ip::tcp::socket socket)
        {
            auto sock = std::make_shared<boost::asio::ip::tcp::socket>(std::move(socket));
            auto buffer = std::make_shared<boost::asio::streambuf>();

            // consume the client's HTTP upgrade request; the client only checks the status line
            boost::asio::async_read_until(*sock, *buffer, "\r\n\r\n",
                [this, sock, buffer](const boost::system::error_code& ec, std::size_t)
                {
                    if (ec)
                        return;

                    auto response = std::make_shared<std::string>(
                        "HTTP/1.1 101 Switching Protocols\r\n"
                        "Upgrade: websocket\r\n"
                        "Connection: Upgrade\r\n"
                        "Sec-WebSocket-Accept: fake\r\n"
                        "\r\n");

                    boost::asio::async_write(*sock, boost::asio::buffer(*response),
                        [this, sock, response](const boost::system::error_code& ec, std::size_t)
                        {
                            if (!ec)
                                startPeer(std::move(*sock));
                        });
                });
        }

        void startPeer(boost::asio::ip::tcp::socket socket)
        {
            peer = std::make_shared<wss::detail::peer>(std::move(socket), false);

            onMetadata = peer->on_metadata_received.connect(
                [this](unsigned signo, const std::string& method, const nlohmann::json& params)
                {
                    handleMetadata(signo, method, params);
                });

            peer->run();

            nlohmann::json commandInterfaces = { { "jsonrpc", nlohmann::json::object() } };
            if (options.transport == CommandTransport::Http)
                commandInterfaces = { { "jsonrpc-http", {
                    { "httpMethod", "POST" },
                    { "httpPath", "/" },
                    { "httpVersion", "1.1" },
                    { "port", httpAcceptor.local_endpoint().port() },
                } } };

            peer->send_metadata(0, "apiVersion", {{ "version", "1.0.0" }});
            peer->send_metadata(0, "init", {
                { "streamId", "FAKE" },
                { "commandInterfaces", commandInterfaces },
            });
            auto signalIds = nlohmann::json::array({ valueSignalId });
            if (options.advertisedStatus)
                signalIds.insert(signalIds.end(), { timeSignalId, statusSignalId, secondSignalId });
            peer->send_metadata(0, "available", {{ "signalIds", signalIds }});
        }

        // Answers a request over the transport it came in on; a request whose reply is never called stays unanswered
        using Reply = std::function<void(const nlohmann::json& response)>;

        struct Request
        {
            nlohmann::json params;
            Reply reply;
        };

        void handleMetadata(unsigned /*signo*/, const std::string& method, const nlohmann::json& params)
        {
            if (method != "request" || !params.is_object())
                return;

            {
                std::scoped_lock lock(mutex);

                // a device that offers only HTTP does not answer in-band, so a client sending in-band would get nothing
                if (options.transport != CommandTransport::InBand)
                {
                    ++wrongTransportRequests;
                    return;
                }

                ++receivedRequests;
            }

            handleRequest(params, [this](const nlohmann::json& response) { peer->send_metadata(0, "response", response); });
        }

        void acceptHttp()
        {
            httpAcceptor.async_accept(
                [this](const boost::system::error_code& ec, boost::asio::ip::tcp::socket socket)
                {
                    if (ec)
                        return;

                    readHttp(std::make_shared<boost::beast::tcp_stream>(std::move(socket)));
                    acceptHttp();
                });
        }

        void readHttp(std::shared_ptr<boost::beast::tcp_stream> stream)
        {
            auto buffer = std::make_shared<boost::beast::flat_buffer>();
            auto request = std::make_shared<boost::beast::http::request<boost::beast::http::string_body>>();

            boost::beast::http::async_read(*stream, *buffer, *request,
                [this, stream, buffer, request](const boost::system::error_code& ec, std::size_t)
                {
                    if (ec)
                        return;

                    auto params = nlohmann::json::parse(request->body(), nullptr, false);
                    if (!params.is_object())
                        return;

                    {
                        std::scoped_lock lock(mutex);
                        ++httpRequests;
                        ++receivedRequests;
                    }

                    // the connection closes unanswered once the last copy of its reply is gone
                    Reply reply = [stream](const nlohmann::json& body)
                    {
                        auto response = std::make_shared<boost::beast::http::response<boost::beast::http::string_body>>(
                            boost::beast::http::status::ok, 11);
                        response->set(boost::beast::http::field::content_type, "application/json");
                        response->body() = body.dump();
                        response->prepare_payload();

                        boost::beast::http::async_write(*stream, *response,
                            [stream, response](const boost::system::error_code&, std::size_t) {});
                    };

                    handleRequest(std::move(params), std::move(reply));
                });
        }

        void handleRequest(nlohmann::json params, Reply reply)
        {
            if (options.requestDelay.count() == 0)
                return runRequest(params, reply);

            delayedRequests.push_back({ std::move(params), std::move(reply) });
            if (delayedRequests.size() == 1)
                runDelayedRequest();
        }

        void runDelayedRequest()
        {
            requestTimer.expires_after(options.requestDelay);
            requestTimer.async_wait(
                [this](const boost::system::error_code& ec)
                {
                    if (ec)
                        return;

                    auto request = std::move(delayedRequests.front());
                    delayedRequests.pop_front();
                    runRequest(request.params, request.reply);

                    if (!delayedRequests.empty())
                        runDelayedRequest();
                });
        }

        void runRequest(const nlohmann::json& params, const Reply& reply)
        {
            const auto id = params.value<nlohmann::json>("id", nullptr);
            const std::string rpcMethod = params.value("method", std::string());

            std::string signalId;
            if (params.contains("params") && params["params"].is_array()
                    && !params["params"].empty() && params["params"][0].is_string())
                signalId = params["params"][0];

            if (rpcMethod == "FAKE.subscribe" && signalId == valueSignalId)
            {
                {
                    std::scoped_lock lock(mutex);
                    ++valueSubscribeRequests;
                    if (valueSubscribeRequests <= options.dropSubscribeRequests)
                        return;  // simulate a dropped request: no response, no effect
                }

                // answered, but dropped: the unsubscribe before it has not run yet
                if (unsubscribing)
                    return reply(result(id));

                valueSubscribed = true;
                streamStart = sampleIndexNow();
                {
                    std::scoped_lock lock(mutex);
                    lastStreamStartIndex = streamStart;
                }
                reply(result(id));
                sendValueSignalFamily();

                if (options.streamData)
                    startStreamingData();
            }

            else if (rpcMethod == "FAKE.subscribe" && signalId == timeSignalId)
            {
                {
                    std::scoped_lock lock(mutex);
                    ++timeSubscribeRequests;
                }

                // only a device that advertises its time signal answers
                if (options.advertisedStatus)
                {
                    reply(result(id));
                    peer->send_metadata(timeSigno, "subscribe", {{ "signalId", timeSignalId }});
                    sendTimeMetadata();
                }
            }

            // a second value signal of the table gets the same blocks of samples as the first one
            else if (rpcMethod == "FAKE.subscribe" && signalId == secondSignalId && options.advertisedStatus)
            {
                reply(result(id));
                peer->send_metadata(secondSigno, "subscribe", {{ "signalId", secondSignalId }});
                peer->send_metadata(secondSigno, "signal", {
                    { "tableId", tableId },
                    { "definition", { { "name", secondSignalId }, { "rule", "explicit" }, { "dataType", "real32" } } },
                });
                secondSubscribed = true;
            }

            // the stream of an advertised status signal: the time signal, then its metadata and the value it has now
            else if (rpcMethod == "FAKE.subscribe" && signalId == statusSignalId && options.advertisedStatus)
            {
                reply(result(id));
                peer->send_metadata(timeSigno, "subscribe", {{ "signalId", timeSignalId }});
                sendTimeMetadata();
                peer->send_metadata(statusSigno, "subscribe", {{ "signalId", statusSignalId }});
                peer->send_metadata(statusSigno, "signal", {
                    { "tableId", tableId },
                    { "definition", { { "name", statusSignalId }, { "rule", "constant" }, { "dataType", "uint64" } } },
                });

                statusSubscribed = true;
                statusBlocks = 0;
                statusData = { { 0, 2 } };
                peer->send_data(statusSigno, boost::asio::buffer(statusData));
            }

            else if (rpcMethod == "FAKE.unsubscribe")
            {
                if (signalId == valueSignalId)
                {
                    {
                        std::scoped_lock lock(mutex);
                        ++valueUnsubscribeRequests;
                    }

                    if (options.unsubscribeTakesEffectAfter.count() == 0)
                    {
                        valueSubscribed = false;
                        reply(result(id));
                        sendUnsubscribed();
                        return;
                    }

                    reply(result(id));
                    unsubscribing = true;
                    unsubscribeTimer.expires_after(options.unsubscribeTakesEffectAfter);
                    unsubscribeTimer.async_wait(
                        [this](const boost::system::error_code& ec)
                        {
                            if (ec)
                                return;
                            unsubscribing = false;
                            valueSubscribed = false;
                            if (peer)
                                sendUnsubscribed();
                        });
                    return;
                }

                reply(result(id));
                if (!options.advertisedStatus)
                    return;

                statusSubscribed = statusSubscribed && signalId != statusSignalId;
                secondSubscribed = secondSubscribed && signalId != secondSignalId;
                const unsigned signo = signalId == statusSignalId ? statusSigno : signalId == timeSignalId ? timeSigno : secondSigno;
                peer->send_metadata(signo, "unsubscribe", {{ "signalId", signalId }});
            }
        }

        static nlohmann::json result(const nlohmann::json& id)
        {
            return {
                { "jsonrpc", "2.0" },
                { "id", id },
                { "result", true },
            };
        }

        // The device's sample clock runs at 5 kHz whether or not anybody is subscribed; a new stream starts where it stands
        std::int64_t sampleIndexNow() const
        {
            return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - created).count() * 5;
        }

        void startStreamingData()
        {
            // give the linear time table its start point, then pump value samples periodically
            if (!options.explicitTime)
            {
                // a peer following the specification sends the absolute start value; an openDAQ server sends the offset only
                const std::int64_t startOffset = options.startInInterpretation ? 0 : options.linearStart.value_or(0);
                timeStart = { streamStart, streamStart + startOffset };
                peer->send_data(timeSigno, boost::asio::buffer(&timeStart, sizeof(timeStart)));
            }

            // the status is 2 until the 150th sample of the stream that follows the metadata fetch, and 5 from there on
            if (options.statusSignal)
            {
                statusData = { { streamStart, 2 } };
                if (valueSubscribeRequests == 2)
                    statusData.push_back({ streamStart + 150, 5 });
                peer->send_data(statusSigno, boost::asio::buffer(statusData));
            }

            sendValueData();
        }

        void sendValueData()
        {
            if (!valueSubscribed)
                return;

            // an explicit time signal sends a timestamp for each value sample, ahead of the values
            if (options.explicitTime)
                peer->send_data(timeSigno, boost::asio::buffer(timeSamples));
            peer->send_data(valueSigno, boost::asio::buffer(valueSamples));
            if (secondSubscribed)
                peer->send_data(secondSigno, boost::asio::buffer(valueSamples));

            // an advertised status signal sends its value again and again: 2 for the first three blocks of value samples, then 5
            if (statusSubscribed)
            {
                statusData = { { 0, ++statusBlocks < 3 ? 2u : 5u } };
                peer->send_data(statusSigno, boost::asio::buffer(statusData));
            }

            dataTimer.expires_after(20ms);
            dataTimer.async_wait(
                [this](const boost::system::error_code& ec)
                {
                    if (!ec)
                        sendValueData();
                });
        }

        // the device reports a status signal unsubscribed along with its value signal
        void sendUnsubscribed()
        {
            peer->send_metadata(valueSigno, "unsubscribe", nlohmann::json::object());
            if (options.statusSignal)
                peer->send_metadata(statusSigno, "unsubscribe", nlohmann::json::object());
        }

        void sendValueSignalFamily()
        {
            // subscribing the value signal implicitly announces its hidden time signal
            peer->send_metadata(valueSigno, "subscribe", {{ "signalId", valueSignalId }});
            if (!options.timeSubscribeWithMetadata)
                peer->send_metadata(timeSigno, "subscribe", {{ "signalId", timeSignalId }});

            if (options.timeMetadataBeforeValue)
            {
                sendTimeMetadata();
                sendValueMetadata();
            }
            else
            {
                sendValueMetadata();
                sendTimeMetadata();
            }
        }

        void sendValueMetadata()
        {
            nlohmann::json metadata = {
                { "tableId", tableId },
                { "valueIndex", streamStart },
                { "relatedSignals", {
                    { { "type", options.relationType }, { "signalId", timeSignalId } },
                } },
                { "definition", {
                    { "name", valueSignalId },
                    { "rule", "explicit" },
                    { "dataType", "real32" },
                } },
            };

            // a table that is named by the ID of its time signal needs no relation
            if (options.advertisedStatus)
                metadata.erase("relatedSignals");

            if (options.rejectValueMetadata)
                metadata["definition"]["resolution"] = { { "num", 1 }, { "denom", 0 } };

            // the device names the status signal in its owner only, and sends its metadata ahead of the owner's
            if (options.statusSignal)
            {
                metadata["relatedSignals"].push_back({ { "type", "status" }, { "signalId", statusSignalId } });
                peer->send_metadata(statusSigno, "subscribe", {{ "signalId", statusSignalId }});
                peer->send_metadata(statusSigno, "signal", {
                    { "tableId", tableId },
                    { "definition", { { "name", statusSignalId }, { "rule", "constant" }, { "dataType", "bitField" }, { "bitField", { { "dataType", "uint64" } } } } },
                });
            }

            peer->send_metadata(valueSigno, "signal", metadata);
        }

        void sendTimeMetadata()
        {
            if (options.withholdTimeMetadata && !timeMetadataReleased)
                return;

            if (options.timeSubscribeWithMetadata)
                peer->send_metadata(timeSigno, "subscribe", {{ "signalId", timeSignalId }});

            nlohmann::json definition = {
                { "name", timeSignalId },
                { "rule", "linear" },
                { "linear", { { "delta", 1 } } },
                { "dataType", "uint64" },
                { "resolution", { { "num", 1 }, { "denom", 1000 } } },
            };

            if (options.explicitTime)
            {
                definition["rule"] = "explicit";
                definition.erase("linear");
            }
            else if (options.linearStart)
                definition["linear"]["start"] = *options.linearStart;

            if (!options.absoluteReference.empty())
                definition["absoluteReference"] = options.absoluteReference;

            nlohmann::json metadata = {
                { "tableId", tableId },
                { "definition", definition },
            };

            if (options.startInInterpretation)
                metadata["interpretation"] = {
                    { "rule", { { "type", 1 }, { "parameters", { { "delta", 1 }, { "start", options.linearStart.value_or(0) } } } } },
                };

            peer->send_metadata(timeSigno, "signal", metadata);

            std::scoped_lock lock(mutex);
            ++timeMetadataSent;
        }

        std::string tableId = "CH1";                 // only set in the constructor
        const std::string valueSignalId = "CH1.value";
        const std::string timeSignalId = "CH1.time";
        const std::string statusSignalId = "CH1.status";
        const std::string secondSignalId = "CH1.second";
        static constexpr unsigned valueSigno = 1;
        static constexpr unsigned timeSigno = 2;
        static constexpr unsigned statusSigno = 3;
        static constexpr unsigned secondSigno = 4;

        Options options;

        boost::asio::io_context ioc{1};
        boost::asio::ip::tcp::acceptor acceptor;
        boost::asio::ip::tcp::acceptor httpAcceptor;
        boost::asio::steady_timer dataTimer;
        boost::asio::steady_timer requestTimer;
        boost::asio::steady_timer unsubscribeTimer;
        std::thread thread;

        // only touched on the ioc thread; an HTTP request's reply holds its connection open
        std::deque<Request> delayedRequests;

        const std::chrono::steady_clock::time_point created = std::chrono::steady_clock::now();
        std::int64_t streamStart = 0;                // only touched on the ioc thread

        // sent by reference from the asynchronous send_data(), so they must outlive the calls
        wss::detail::streaming_protocol::linear_payload timeStart{0, 0};

        // a constant-rule entry on the wire: the value index of a change and the value from there on, without padding
        #pragma pack(push, 1)
        struct StatusChange
        {
            std::int64_t valueIndex;
            std::uint64_t value;
        };
        #pragma pack(pop)
        std::vector<StatusChange> statusData;
        bool statusSubscribed = false;               // only touched on the ioc thread
        bool secondSubscribed = false;               // only touched on the ioc thread
        unsigned statusBlocks = 0;                   // only touched on the ioc thread
        const std::vector<float> valueSamples = std::vector<float>(100, 1.0f);
        const std::vector<std::uint64_t> timeSamples = []
        {
            std::vector<std::uint64_t> samples(100);
            std::iota(samples.begin(), samples.end(), 1000);
            return samples;
        }();

        bool valueSubscribed = false;  // only touched on the ioc thread
        bool unsubscribing = false;    // an answered unsubscribe has not run yet; only touched on the ioc thread
        bool timeMetadataReleased = false;  // only touched on the ioc thread

        std::shared_ptr<wss::detail::peer> peer;
        boost::signals2::scoped_connection onMetadata;

        std::mutex mutex;
        unsigned acceptedConnections = 0;
        unsigned httpRequests = 0;
        unsigned wrongTransportRequests = 0;
        unsigned receivedRequests = 0;
        unsigned valueSubscribeRequests = 0;
        unsigned timeSubscribeRequests = 0;
        unsigned valueUnsubscribeRequests = 0;
        unsigned timeMetadataSent = 0;
        std::int64_t lastStreamStartIndex = 0;
};

// An Instance owns the device so that teardown runs the device's removal path;
// creating a device directly from the module would leak it (and fail the leak listener)
InstancePtr createClientInstance()
{
    auto instance = Instance("[[none]]");

    ModulePtr module;
    createModule(&module, instance.getContext());
    instance.getModuleManager().addModule(module);

    return instance;
}

DevicePtr connectDevice(const InstancePtr& instance, std::uint16_t port)
{
    return instance.addDevice("daq.lt://127.0.0.1:" + std::to_string(port) + "/");
}

SignalPtr findSignalByName(const ListPtr<ISignal>& signals, const std::string& name)
{
    for (const auto& signal : signals)
        if (signal.getDescriptor().assigned() && signal.getDescriptor().getName() == name)
            return signal;
    return nullptr;
}

// Waits for a condition that raises no event, returning as soon as it holds; false if the timeout elapses first
bool waitUntil(const std::function<bool()>& condition, std::chrono::milliseconds timeout = 10s)
{
    for (const auto deadline = std::chrono::steady_clock::now() + timeout; !condition();)
    {
        if (std::chrono::steady_clock::now() >= deadline)
            return false;
        std::this_thread::sleep_for(1ms);
    }

    return true;
}

// Returns the signal the moment it appears, like an application that subscribes every new signal on sight
// (lt_race polls every millisecond, 2026-08-19)
SignalPtr waitForSignal(const DevicePtr& device, const std::string& name)
{
    SignalPtr signal;
    waitUntil([&] { return (signal = findSignalByName(device.getSignals(search::Recursive(search::Any())), name)).assigned(); });
    return signal;
}

// Waits until the device exposes the expected number of signals; returns the signals it exposes when the wait ends
ListPtr<ISignal> waitForSignals(const DevicePtr& device, size_t expectedCount)
{
    ListPtr<ISignal> signals;
    waitUntil([&] { return (signals = device.getSignals(search::Recursive(search::Any()))).getCount() >= expectedCount; });
    return signals;
}

// Bundles the connected client so tests keep the owning Instance alive
struct ClientSetup
{
    InstancePtr instance;
    DevicePtr device;
    ListPtr<ISignal> signals;
};

ClientSetup connectAndWaitForSignals(const FakeLtPeer& peer, size_t expectedCount = 2)
{
    ClientSetup setup;
    setup.instance = createClientInstance();
    setup.device = connectDevice(setup.instance, peer.port());
    setup.signals = waitForSignals(setup.device, expectedCount);
    return setup;
}

// Builds a Float64/Int64 stream reader on the signal, subscribing it
auto buildStreamReader(const SignalPtr& signal)
{
    return daq::StreamReaderBuilder()
        .setSignal(signal)
        .setValueReadType(daq::SampleType::Float64)
        .setDomainReadType(daq::SampleType::Int64)
        .setSkipEvents(true)
        .build();
}

// Waits up to the timeout for count samples, stopping early at a domain gap; returns the domain values of those it read
template <typename Reader>
std::vector<std::int64_t> readDomain(Reader& reader, SizeT count, std::chrono::milliseconds timeout)
{
    std::vector<double> values(count);
    std::vector<std::int64_t> domain(count);
    reader.readWithDomain(values.data(), domain.data(), &count, static_cast<SizeT>(timeout.count()));
    domain.resize(count);
    return domain;
}

// Reads until the stream the ack starts has delivered two packets, failing at a domain gap; returns the samples read after the ack
template <typename Reader>
SizeT readNewStreamWithoutDomainGap(Reader& reader, const std::future<void>& acked)
{
    std::vector<double> values(100);
    std::vector<std::int64_t> domain(100);
    SizeT samples = 0;
    SizeT samplesAfterAck = 0;

    for (const auto deadline = std::chrono::steady_clock::now() + 10s;
         samplesAfterAck < 200 && std::chrono::steady_clock::now() < deadline;)
    {
        const bool ackedBefore = acked.wait_for(0s) == std::future_status::ready;
        SizeT count = values.size();
        const auto status = reader.readWithDomain(values.data(), domain.data(), &count, 100);
        samples += count;
        if (ackedBefore)
            samplesAfterAck += count;

        if (status.getReadStatus() == ReadStatus::Event
                && status.getEventPacket().getEventId() == event_packet_id::IMPLICIT_DOMAIN_GAP_DETECTED)
        {
            ADD_FAILURE() << "domain gap after " << samples << " samples";
            break;
        }
    }

    return samplesAfterAck;
}

// Creates the streaming object on its own, without the device that normally owns it
StreamingPtr createStreaming(const FakeLtPeer& peer)
{
    return createWithImplementation<IStreaming, websocket_streaming::WsStreaming>(
        String("daq.lt://127.0.0.1:" + std::to_string(peer.port()) + "/"), NullContext(), nullptr);
}

// The device's sample clock runs regardless, so a new stream's domain values count from the start plus where the clock stands
void expectFirstDomainValue(FakeLtPeer& peer, const SignalPtr& signal, std::int64_t start)
{
    auto reader = buildStreamReader(signal);
    const auto domain = readDomain(reader, 1, 3s);
    ASSERT_EQ(domain.size(), 1u) << "no data";

    const std::int64_t streamStart = peer.lastStreamStart();
    EXPECT_GE(domain[0], start + streamStart);
    EXPECT_EQ((domain[0] - start - streamStart) % 100, 0);
}

}  // namespace

class DeviceCompatibilityTest : public testing::TestWithParam<CommandTransport>
{
    protected:

        // The options of a fake device whose command interface uses the transport under test
        FakeLtPeer::Options peerOptions() const
        {
            FakeLtPeer::Options options;
            options.transport = GetParam();
            return options;
        }
};

INSTANTIATE_TEST_SUITE_P(
    CommandTransports,
    DeviceCompatibilityTest,
    testing::Values(CommandTransport::InBand, CommandTransport::Http),
    [](const testing::TestParamInfo<CommandTransport>& info) { return std::string(transportName(info.param)); });

TEST_P(DeviceCompatibilityTest, HiddenDomainSignalIsLinked)
{
    FakeLtPeer peer(peerOptions());
    auto [instance, device, signals] = connectAndWaitForSignals(peer);
    ASSERT_EQ(signals.getCount(), 2u);

    auto valueSignal = findSignalByName(signals, "CH1.value");
    auto timeSignal = findSignalByName(signals, "CH1.time");
    ASSERT_TRUE(valueSignal.assigned());
    ASSERT_TRUE(timeSignal.assigned());

    ASSERT_TRUE(valueSignal.getDomainSignal().assigned());
    ASSERT_EQ(valueSignal.getDomainSignal(), timeSignal);

    // every other test relies on the client sending its requests over the command interface the device offers
    EXPECT_EQ(peer.wrongTransportRequestCount(), 0u);
    if (GetParam() == CommandTransport::Http)
        EXPECT_GE(peer.httpRequestCount(), 1u);
    else
        EXPECT_EQ(peer.httpRequestCount(), 0u);
}

// The specification's "linear.start" is the absolute value of the next sample
TEST_P(DeviceCompatibilityTest, AbsoluteLinearStartIsNotAddedTwice)
{
    constexpr std::int64_t start = 5003;  // not a multiple of the 100-sample packets

    auto options = peerOptions();
    options.relationType = "domain";
    options.streamData = true;
    options.linearStart = start;
    options.absoluteReference = "1970-01-01T00:00:00.0";

    FakeLtPeer peer(options);
    auto [instance, device, signals] = connectAndWaitForSignals(peer);
    ASSERT_EQ(signals.getCount(), 2u);
    auto valueSignal = findSignalByName(signals, "CH1.value");
    ASSERT_TRUE(valueSignal.assigned());
    ASSERT_EQ(valueSignal.getDomainSignal(), findSignalByName(signals, "CH1.time"));

    auto domainDescriptor = valueSignal.getDomainSignal().getDescriptor();
    EXPECT_EQ(static_cast<Int>(domainDescriptor.getRule().getParameters().get("start")), 0);
    EXPECT_EQ(domainDescriptor.getOrigin().toStdString(), "1970-01-01T00:00:00.0");

    expectFirstDomainValue(peer, valueSignal, start);
}

// openDAQ servers send their rule start in "interpretation" and only the offset in the data
TEST_P(DeviceCompatibilityTest, OpenDaqServerLinearStartIsKept)
{
    constexpr std::int64_t start = 5003;

    auto options = peerOptions();
    options.streamData = true;
    options.linearStart = start;
    options.startInInterpretation = true;

    FakeLtPeer peer(options);
    auto [instance, device, signals] = connectAndWaitForSignals(peer);
    auto valueSignal = findSignalByName(signals, "CH1.value");
    ASSERT_TRUE(valueSignal.assigned());
    ASSERT_TRUE(valueSignal.getDomainSignal().assigned());

    auto domainDescriptor = valueSignal.getDomainSignal().getDescriptor();
    EXPECT_EQ(static_cast<Int>(domainDescriptor.getRule().getParameters().get("start")), start);

    expectFirstDomainValue(peer, valueSignal, start);
}

// The value signal publishes without waiting for its time signal's metadata, and is linked to it once it arrives
TEST_P(DeviceCompatibilityTest, DomainMetadataArrivingLateIsStillLinked)
{
    auto options = peerOptions();
    options.timeMetadataBeforeValue = false;
    options.withholdTimeMetadata = true;

    FakeLtPeer peer(options);
    auto [instance, device, signals] = connectAndWaitForSignals(peer, 1);
    ASSERT_EQ(signals.getCount(), 1u);

    auto valueSignal = findSignalByName(signals, "CH1.value");
    ASSERT_TRUE(valueSignal.assigned());
    ASSERT_FALSE(valueSignal.getDomainSignal().assigned());

    // connected before the time signal's metadata arrives, the reader learns the domain from an event
    auto reader = PacketReader(valueSignal);
    peer.releaseTimeMetadata();

    // the link lands after the time signal is added, so the signal count does not show it
    ASSERT_TRUE(waitUntil([&] { return valueSignal.getDomainSignal().assigned(); }));
    ASSERT_EQ(valueSignal.getDomainSignal(),
        findSignalByName(device.getSignals(search::Recursive(search::Any())), "CH1.time"));

    DataDescriptorPtr domainDescriptor;
    for (const auto& packet : reader.readAll())
        if (const auto event = packet.asPtrOrNull<IEventPacket>();
                event.assigned() && event.getEventId() == event_packet_id::DATA_DESCRIPTOR_CHANGED)
            if (const DataDescriptorPtr descriptor = event.getParameters().get(event_packet_param::DOMAIN_DATA_DESCRIPTOR);
                    descriptor.assigned())
                domainDescriptor = descriptor;

    ASSERT_TRUE(domainDescriptor.assigned());
    ASSERT_EQ(domainDescriptor.getName(), "CH1.time");
}

// Several devices link their time signals at once, late or at publication, while readers come and go and the links are
// read on another thread. Servers that forward a signal (native, LT) learn of a late link only from the core event a
// local signal raises: each late link raises one naming its own time signal, a link made at publication raises none,
// and the linked signals deliver data with a rising domain.
TEST_P(DeviceCompatibilityTest, DomainLinksHoldUnderStress)
{
    constexpr std::size_t deviceCount = 6;
    constexpr int rounds = 5;

    auto instance = createClientInstance();

    // owned by the handler, which stays subscribed until the instance is gone
    struct Links
    {
        std::mutex mutex;
        std::map<std::string, std::vector<std::string>> domainIds;  // value signal global ID -> domain IDs of its events
    };
    auto links = std::make_shared<Links>();
    instance.getContext().getOnCoreEvent() += [links](const ComponentPtr& component, const CoreEventArgsPtr& args)
    {
        if (args.getEventId() != static_cast<Int>(CoreEventId::AttributeChanged))
            return;
        if (!(args.getParameters().get("AttributeName") == "DomainSignal"))
            return;

        const SignalPtr domainSignal = args.getParameters().get("DomainSignal");
        std::scoped_lock lock(links->mutex);
        links->domainIds[component.getGlobalId().toStdString()].push_back(
            domainSignal.assigned() ? domainSignal.getGlobalId().toStdString() : "");
    };
    const auto eventsOf = [&links](const SignalPtr& signal)
    {
        std::scoped_lock lock(links->mutex);
        return links->domainIds[signal.getGlobalId().toStdString()];
    };

    // no SCOPED_TRACE: its per-thread storage is allocated on first use, and the Windows debug leak check counts it
    for (int round = 0; round < rounds; ++round)
    {
        // even devices send their time signal's metadata only when released, odd ones before the value signal's
        std::vector<std::unique_ptr<FakeLtPeer>> peers;
        std::vector<DevicePtr> devices;
        std::vector<SignalPtr> values;
        for (std::size_t i = 0; i < deviceCount; ++i)
        {
            auto options = peerOptions();
            options.streamData = true;
            options.timeMetadataBeforeValue = i % 2 == 1;
            options.withholdTimeMetadata = i % 2 == 0;

            peers.push_back(std::make_unique<FakeLtPeer>(options));
            devices.push_back(connectDevice(instance, peers.back()->port()));
            values.push_back(waitForSignal(devices.back(), "CH1.value"));
            ASSERT_TRUE(values.back().assigned()) << "round " << round << ", device " << i;
        }

        std::atomic<bool> stop{false};
        std::atomic<unsigned> churnErrors{0};
        std::thread churn([&]
        {
            while (!stop)
            {
                for (const auto& value : values)
                {
                    try
                    {
                        auto reader = buildStreamReader(value);
                        value.getDomainSignal();
                    }
                    catch (...)
                    {
                        ++churnErrors;
                    }
                }

                // a pace a device can answer over HTTP, one connection per request
                std::this_thread::sleep_for(5ms);
            }
        });

        // joined on every exit, a failed assertion included
        struct Joiner
        {
            std::atomic<bool>& stop;
            std::thread& thread;
            ~Joiner()
            {
                stop = true;
                if (thread.joinable())
                    thread.join();
            }
        } joiner{stop, churn};

        for (std::size_t i = 0; i < deviceCount; i += 2)
            peers[i]->releaseTimeMetadata();

        ASSERT_TRUE(waitUntil([&]
        {
            return std::all_of(values.begin(), values.end(), [](const SignalPtr& value) { return value.getDomainSignal().assigned(); });
        })) << "round " << round;
        for (std::size_t i = 0; i < deviceCount; i += 2)
            ASSERT_TRUE(waitUntil([&] { return !eventsOf(values[i]).empty(); })) << "round " << round << ", device " << i;

        stop = true;
        churn.join();
        EXPECT_EQ(churnErrors, 0u) << "round " << round;

        for (std::size_t i = 0; i < deviceCount; ++i)
        {
            const auto timeSignal = findSignalByName(devices[i].getSignals(search::Recursive(search::Any())), "CH1.time");
            ASSERT_TRUE(timeSignal.assigned()) << "round " << round << ", device " << i;
            EXPECT_EQ(values[i].getDomainSignal(), timeSignal) << "round " << round << ", device " << i;

            if (i % 2 == 0)
                EXPECT_EQ(eventsOf(values[i]), std::vector<std::string>{timeSignal.getGlobalId().toStdString()})
                    << "round " << round << ", device " << i;
            else
                EXPECT_TRUE(eventsOf(values[i]).empty()) << "round " << round << ", device " << i;

            auto reader = buildStreamReader(values[i]);
            const auto domain = readDomain(reader, 200, 3s);
            ASSERT_GT(domain.size(), 0u) << "round " << round << ", device " << i;
            EXPECT_EQ(std::adjacent_find(domain.begin(), domain.end(), std::greater_equal<>()), domain.end())
                << "round " << round << ", device " << i;
        }

        for (const auto& device : devices)
            instance.removeDevice(device);
    }
}

// An LT server forwarding the device announces the value signal again once it is linked late, so its clients link it too
TEST_P(DeviceCompatibilityTest, LateDomainLinkReachesClientsOfAForwardingServer)
{
    auto options = peerOptions();
    options.timeMetadataBeforeValue = false;
    options.withholdTimeMetadata = true;

    FakeLtPeer peer(options);
    auto gateway = connectAndWaitForSignals(peer, 1);

    const std::uint16_t port = GetParam() == CommandTransport::InBand ? 7690 : 7691;
    auto config = PropertyObject();
    config.addProperty(BoolProperty(websocket_streaming::PROPERTY_ENABLE_WS_STREAMING_PORT_SERVER, True));
    config.addProperty(BoolProperty(websocket_streaming::PROPERTY_ENABLE_WS_CONTROL_PORT_SERVER, False));
    config.addProperty(IntProperty(websocket_streaming::PROPERTY_WS_STREAMING_PORT_SERVER, port));
    auto server = createWithImplementation<IServer, websocket_streaming::WsStreamingServer>(
        gateway.instance.getRootDevice(), config, gateway.instance.getContext());

    auto client = createClientInstance();
    auto forwarded = connectDevice(client, port);
    const auto forwardedValue = [&forwarded]
    {
        return findSignalByName(forwarded.getSignals(search::Recursive(search::Any())), "CH1.value");
    };
    ASSERT_TRUE(waitUntil([&] { return forwardedValue().assigned(); }));
    ASSERT_FALSE(forwardedValue().getDomainSignal().assigned());

    peer.releaseTimeMetadata();

    ASSERT_TRUE(waitUntil([&]
    {
        const auto value = forwardedValue();
        return value.assigned() && value.getDomainSignal().assigned();
    }));
    ASSERT_EQ(forwardedValue().getDomainSignal().getDescriptor().getName(), "CH1.time");

    server.stop();
}

// The value signal publishes before the device mentions its time signal; its next metadata finds the time signal
TEST_P(DeviceCompatibilityTest, HiddenDomainFoundAfterPublicationIsLinked)
{
    auto options = peerOptions();
    options.timeMetadataBeforeValue = false;
    options.withholdTimeMetadata = true;
    options.timeSubscribeWithMetadata = true;
    FakeLtPeer peer(options);

    auto [instance, device, signals] = connectAndWaitForSignals(peer, 1);
    auto valueSignal = findSignalByName(signals, "CH1.value");
    ASSERT_TRUE(valueSignal.assigned());
    ASSERT_FALSE(valueSignal.getDomainSignal().assigned());

    // once the device has mentioned the time signal, a subscribe brings the value signal's metadata again
    peer.releaseTimeMetadata();
    ASSERT_TRUE(waitUntil([&] { return peer.timeMetadataCount() >= 1; }));
    auto reader = PacketReader(valueSignal);

    ASSERT_TRUE(waitUntil([&] { return valueSignal.getDomainSignal().assigned(); }));
    ASSERT_EQ(valueSignal.getDomainSignal(),
        findSignalByName(device.getSignals(search::Recursive(search::Any())), "CH1.time"));
}

// The device may have run a request whose connection closed unanswered, so sending it again could run it twice:
// a dropped metadata fetch is final, and its signal is not published
TEST_P(DeviceCompatibilityTest, DroppedSubscribeRequestIsNotSentAgain)
{
    if (GetParam() == CommandTransport::InBand)
        GTEST_SKIP() << "no device drops in-band requests";

    auto options = peerOptions();
    options.dropSubscribeRequests = 1;
    FakeLtPeer peer(options);

    auto instance = createClientInstance();
    auto device = connectDevice(instance, peer.port());
    ASSERT_TRUE(waitUntil([&] { return peer.subscribeRequestCount() >= 1; })) << "the metadata fetch never started";

    // requests go one at a time, so the time signal's fetch, sent from now on, reaches the device after any resend
    peer.advertiseTimeSignal();
    // a resent fetch would have published the value signal and linked the time signal, which then needs no fetch
    ASSERT_TRUE(waitUntil([&] { return peer.timeSubscribeRequestCount() >= 1; }))
        << "the time signal was never fetched; value signal subscribe requests: " << peer.subscribeRequestCount();

    EXPECT_EQ(peer.subscribeRequestCount(), 1u);
    EXPECT_FALSE(findSignalByName(device.getSignals(search::Recursive(search::Any())), "CH1.value").assigned());
}

TEST_P(DeviceCompatibilityTest, ReadvertisedHiddenDomainSignalStartsNoNewFetch)
{
    FakeLtPeer peer(peerOptions());
    auto [instance, device, signals] = connectAndWaitForSignals(peer);
    ASSERT_EQ(signals.getCount(), 2u);

    // the device now advertises the already-published hidden time signal
    peer.advertiseTimeSignal();
    std::this_thread::sleep_for(500ms);

    // no duplicate signal, the domain link is intact, and no fetch subscribe was sent for it
    signals = device.getSignals(search::Recursive(search::Any()));
    ASSERT_EQ(signals.getCount(), 2u);

    auto valueSignal = findSignalByName(signals, "CH1.value");
    ASSERT_TRUE(valueSignal.assigned());
    ASSERT_TRUE(valueSignal.getDomainSignal().assigned());

    ASSERT_EQ(peer.timeSubscribeRequestCount(), 0u);
}

// A reader destroyed on the I/O thread (its last reference held by a packet in delivery) unsubscribes from there, and
// a reader connected right after subscribes from another thread: the subscribe must not run first, or it is refused
// as a duplicate and the unsubscribe that follows ends the new reader's data
TEST_P(DeviceCompatibilityTest, UnsubscribeFromTheIoThreadAndSubscribeElsewhereRunInOrder)
{
    auto options = peerOptions();
    options.streamData = true;
    FakeLtPeer peer(options);

    // outlive the instance, whose I/O thread raises the acks
    std::mutex readerMutex;
    std::optional<decltype(buildStreamReader(SignalPtr()))> firstReader;
    std::promise<void> firstReleased;
    std::promise<void> secondConnected;
    auto secondConnectedFuture = secondConnected.get_future();
    std::promise<void> resubscribed;
    std::atomic<unsigned> subscribeAcks{0};

    auto instance = createClientInstance();
    auto device = connectDevice(instance, peer.port());
    auto valueSignal = waitForSignal(device, "CH1.value");
    ASSERT_TRUE(valueSignal.assigned());

    valueSignal.asPtr<IMirroredSignalConfig>().getOnSubscribeComplete() +=
        [&](MirroredSignalConfigPtr&, SubscriptionEventArgsPtr&)
        {
            const unsigned ack = ++subscribeAcks;
            if (ack == 1)
            {
                // on the I/O thread: the first reader unsubscribes from here, and the second subscribes meanwhile
                {
                    std::scoped_lock lock(readerMutex);
                    firstReader.reset();
                }
                firstReleased.set_value();
                secondConnectedFuture.wait_for(10s);
            }
            else if (ack == 2)
            {
                resubscribed.set_value();
            }
        };

    {
        std::scoped_lock lock(readerMutex);
        firstReader = buildStreamReader(valueSignal);
    }

    ASSERT_EQ(firstReleased.get_future().wait_for(10s), std::future_status::ready) << "the first subscribe was never acknowledged";
    auto secondReader = buildStreamReader(valueSignal);
    secondConnected.set_value();

    ASSERT_EQ(resubscribed.get_future().wait_for(10s), std::future_status::ready) << "the second subscribe was never acknowledged";

    // a read stops at a domain gap, which the old stream's last packets can leave in front of the new stream
    SizeT samples = 0;
    for (const auto deadline = std::chrono::steady_clock::now() + 10s; samples == 0 && std::chrono::steady_clock::now() < deadline;)
        samples = readDomain(secondReader, 1, 100ms).size();
    EXPECT_EQ(samples, 1u) << "no data for the second reader";
}

// A device that answers an unsubscribe before it runs it drops a subscribe that arrives until then (T100), so the client
// holds the subscribe until the device reports the signal unsubscribed
TEST_P(DeviceCompatibilityTest, SubscribeRightAfterAnUnsubscribeGetsData)
{
    auto options = peerOptions();
    options.streamData = true;
    options.unsubscribeTakesEffectAfter = 40ms;

    FakeLtPeer peer(options);
    auto [instance, device, signals] = connectAndWaitForSignals(peer);
    auto valueSignal = findSignalByName(signals, "CH1.value");
    ASSERT_TRUE(valueSignal.assigned());

    auto reader = buildStreamReader(valueSignal);
    ASSERT_EQ(readDomain(reader, 1, 10s).size(), 1u) << "the first subscribe got no data";

    // the next reader subscribes while the device still runs the unsubscribe of the released one
    reader.release();
    reader = buildStreamReader(valueSignal);
    EXPECT_EQ(readDomain(reader, 1, 3s).size(), 1u) << "the subscribe sent during the unsubscribe was dropped";
}

// The metadata fetch's subscription is released at publication, so the same holds for a subscribe made the moment the
// signal appears
TEST_P(DeviceCompatibilityTest, SubscribeAtPublicationWaitsForTheFetchRelease)
{
    auto options = peerOptions();
    options.streamData = true;
    options.unsubscribeTakesEffectAfter = 40ms;

    FakeLtPeer peer(options);
    auto instance = createClientInstance();
    auto device = connectDevice(instance, peer.port());
    auto valueSignal = waitForSignal(device, "CH1.value");
    ASSERT_TRUE(valueSignal.assigned());

    auto reader = buildStreamReader(valueSignal);
    EXPECT_EQ(readDomain(reader, 1, 3s).size(), 1u) << "the subscribe sent during the fetch release was dropped";
}

// The old stream flows until the device has run the unsubscribe, and the resubscribe starts a new one where the
// device's clock stands: data of the old stream must not reach the new reader, or it sees a domain gap
TEST_P(DeviceCompatibilityTest, ResubscribeWithinOneRoundTripGetsNoDomainGap)
{
    auto options = peerOptions();
    options.streamData = true;
    options.requestDelay = 200ms;  // the device's pace, not a wait: the old stream flows while it runs the unsubscribe
    FakeLtPeer peer(options);

    // outlive the instance, whose I/O thread raises the acks
    std::atomic<unsigned> subscribeAcks{0};
    std::promise<void> resubscribed;

    auto [instance, device, signals] = connectAndWaitForSignals(peer);
    ASSERT_EQ(signals.getCount(), 2u);

    auto valueSignal = findSignalByName(signals, "CH1.value");
    ASSERT_TRUE(valueSignal.assigned());
    valueSignal.asPtr<IMirroredSignalConfig>().getOnSubscribeComplete() +=
        [&](MirroredSignalConfigPtr&, SubscriptionEventArgsPtr&) { if (++subscribeAcks == 2) resubscribed.set_value(); };

    auto reader = buildStreamReader(valueSignal);
    ASSERT_EQ(readDomain(reader, 1, 10s).size(), 1u) << "the old stream does not flow";

    // a packet in delivery can delay the unsubscribe of a released reader, and a reader connected before it shares the subscription
    const auto requestsBefore = peer.receivedRequestCount();
    reader.release();
    // so the next reader subscribes once the unsubscribe reached the device, which has not answered it yet
    ASSERT_TRUE(waitUntil([&] { return peer.receivedRequestCount() > requestsBefore; })) << "the unsubscribe never went out";
    reader = buildStreamReader(valueSignal);

    EXPECT_GE(readNewStreamWithoutDomainGap(reader, resubscribed.get_future()), 200u);
}

// openDAQ never subscribes a domain signal itself, yet the data of an explicit one must reach the values it times
TEST_P(DeviceCompatibilityTest, ExplicitDomainValuesReachTheReader)
{
    auto options = peerOptions();
    options.streamData = true;
    options.explicitTime = true;
    FakeLtPeer peer(options);

    auto [instance, device, signals] = connectAndWaitForSignals(peer);
    ASSERT_EQ(signals.getCount(), 2u);

    auto valueSignal = findSignalByName(signals, "CH1.value");
    ASSERT_TRUE(valueSignal.assigned());
    ASSERT_TRUE(valueSignal.getDomainSignal().assigned());

    auto reader = buildStreamReader(valueSignal);
    const auto domain = readDomain(reader, 100, 10s);

    ASSERT_GT(domain.size(), 0u);
    for (SizeT i = 0; i < domain.size(); ++i)
        ASSERT_TRUE(domain[i] >= 1000 && domain[i] < 1100) << "sample " << i << " has the domain value " << domain[i];
}

// The fetch subscription's stream flows until the device has run its release, and the application's subscribe starts
// a new stream where the device's clock stands: the fetch's data must not reach the reader, or it sees a domain gap
TEST_P(DeviceCompatibilityTest, ReaderConnectedAtPublicationGetsNoDomainGap)
{
    auto options = peerOptions();
    options.streamData = true;
    options.requestDelay = 200ms;  // the device's pace, not a wait: the fetch's stream flows while it runs the release
    FakeLtPeer peer(options);

    // outlive the instance, whose I/O thread raises the acks
    std::atomic<unsigned> subscribeAcks{0};
    std::atomic<unsigned> unsubscribeAcks{0};
    std::promise<void> subscribed;

    auto instance = createClientInstance();
    auto device = connectDevice(instance, peer.port());

    // subscribe the moment the signal appears, while the release of its fetch subscription is in flight
    auto valueSignal = waitForSignal(device, "CH1.value");
    ASSERT_TRUE(valueSignal.assigned());

    auto mirrored = valueSignal.asPtr<IMirroredSignalConfig>();
    mirrored.getOnSubscribeComplete() +=
        [&](MirroredSignalConfigPtr&, SubscriptionEventArgsPtr&) { if (++subscribeAcks == 1) subscribed.set_value(); };
    mirrored.getOnUnsubscribeComplete() +=
        [&](MirroredSignalConfigPtr&, SubscriptionEventArgsPtr&) { ++unsubscribeAcks; };

    auto reader = buildStreamReader(valueSignal);
    EXPECT_GE(readNewStreamWithoutDomainGap(reader, subscribed.get_future()), 200u);

    // the device's ack of the fetch subscription's release must not be taken for an answer to the application
    EXPECT_EQ(subscribeAcks.load(), 1u);
    EXPECT_EQ(unsubscribeAcks.load(), 0u);
    EXPECT_EQ(peer.subscribeRequestCount(), 2u);         // the fetch, then the application
    EXPECT_EQ(peer.valueUnsubscribeRequestCount(), 1u);  // the release of the fetch subscription
}

// Until the application subscribes, the fetch subscription is released, once, and nothing else is sent
TEST_P(DeviceCompatibilityTest, UnusedFetchSubscriptionIsReleased)
{
    FakeLtPeer peer(peerOptions());
    auto [instance, device, signals] = connectAndWaitForSignals(peer);
    ASSERT_EQ(signals.getCount(), 2u);

    ASSERT_TRUE(waitUntil([&] { return peer.valueUnsubscribeRequestCount() >= 1; }));

    // requests run in order, so once a subscribe sent now is counted, any second release or subscribe sent before it is too
    auto valueSignal = findSignalByName(signals, "CH1.value");
    ASSERT_TRUE(valueSignal.assigned());
    auto reader = buildStreamReader(valueSignal);
    ASSERT_TRUE(waitUntil([&] { return peer.subscribeRequestCount() >= 2; })) << "the reader's subscribe never reached the device";

    EXPECT_EQ(peer.valueUnsubscribeRequestCount(), 1u);
    EXPECT_EQ(peer.subscribeRequestCount(), 2u);  // the fetch, then the reader
}

TEST_P(DeviceCompatibilityTest, SignalWithRejectedMetadataReleasesItsFetch)
{
    auto options = peerOptions();
    options.rejectValueMetadata = true;
    options.streamData = true;  // data for a signal without a descriptor must not end the process
    FakeLtPeer peer(options);

    auto instance = createClientInstance();
    auto device = connectDevice(instance, peer.port());

    ASSERT_TRUE(waitUntil([&] { return peer.valueUnsubscribeRequestCount() >= 1; })) << "the fetch subscription is kept";
    EXPECT_EQ(peer.valueUnsubscribeRequestCount(), 1u);
    EXPECT_EQ(device.getSignals(search::Recursive(search::Any())).getCount(), 0u);
}

// The device connects its slots after creating the streaming object, and each signal is published only once
TEST_P(DeviceCompatibilityTest, NoSignalIsPublishedBeforeTheOwnerListens)
{
    FakeLtPeer peer(peerOptions());

    // declared before the streaming object, whose destructor joins the I/O thread that runs the slot
    std::promise<void> bothPublished;
    unsigned published = 0;

    auto streaming = createStreaming(peer);
    // constructing does not connect: a connecting constructor returns only after the peer has accepted the connection
    EXPECT_EQ(peer.acceptedConnectionCount(), 0u);
    auto& wsStreaming = static_cast<websocket_streaming::WsStreaming&>(*streaming.getObject());

    boost::signals2::scoped_connection slot = wsStreaming.onSignalAvailable.connect(
        [&](wss::remote_signal_ptr, wss::remote_signal_ptr, const DataDescriptorPtr&)
        {
            if (++published == 2)
                bothPublished.set_value();
        });
    wsStreaming.connect();

    // the hidden time signal and the value signal that references it
    ASSERT_EQ(bothPublished.get_future().wait_for(5s), std::future_status::ready);
}

// The T100 and digiBOX name a status signal only in its value signal, stream it with that signal and tell each change by its value index
TEST_P(DeviceCompatibilityTest, StatusSignalIsPublishedAndStreamsItsChanges)
{
    auto options = peerOptions();
    options.statusSignal = true;
    options.streamData = true;
    FakeLtPeer peer(options);

    auto [instance, device, signals] = connectAndWaitForSignals(peer, 3);
    auto statusSignal = findSignalByName(signals, "CH1.status");
    ASSERT_TRUE(statusSignal.assigned());
    EXPECT_EQ(statusSignal.getDescriptor().getSampleType(), SampleType::UInt64);
    EXPECT_EQ(statusSignal.getDescriptor().getRule().getType(), DataRuleType::Constant);
    EXPECT_EQ(statusSignal.getDomainSignal(), findSignalByName(signals, "CH1.time"));
    ASSERT_TRUE(waitUntil([&] { return peer.valueUnsubscribeRequestCount() == 1; })) << "the metadata fetch was not released";

    {
        auto reader = daq::StreamReaderBuilder()
            .setSignal(statusSignal)
            .setValueReadType(daq::SampleType::UInt64)
            .setDomainReadType(daq::SampleType::Int64)
            .setSkipEvents(true)
            .build();

        // the fake sends 100 samples per packet, so the change is in the middle of the second packet
        std::vector<std::uint64_t> values(200);
        std::vector<std::int64_t> domain(200);
        SizeT count = 200;
        reader.readWithDomain(values.data(), domain.data(), &count, 10000);

        ASSERT_EQ(count, 200u);
        EXPECT_EQ(domain[199] - domain[0], 199);
        for (SizeT i = 0; i < count; ++i)
            ASSERT_EQ(values[i], i < 150 ? 2u : 5u) << "sample " << i;
    }

    EXPECT_TRUE(waitUntil([&] { return peer.valueUnsubscribeRequestCount() == 2; }))
        << "the value signal stays subscribed after the last reader of its status signal is gone";
}

// The HBK 3070 advertises a status signal that has a stream of its own and sends its value at the value index 0: the value
// holds from the next block of samples that the value signal of its table gets, and the status signal gets the same blocks
TEST_P(DeviceCompatibilityTest, AdvertisedConstantSignalStreamsWithTheValueSignalOfItsTable)
{
    auto options = peerOptions();
    options.advertisedStatus = true;
    options.streamData = true;
    FakeLtPeer peer(options);

    auto [instance, device, signals] = connectAndWaitForSignals(peer, 4);
    auto statusSignal = findSignalByName(signals, "CH1.status");
    ASSERT_TRUE(statusSignal.assigned());
    EXPECT_EQ(statusSignal.getDomainSignal(), findSignalByName(signals, "CH1.time"));
    ASSERT_TRUE(waitUntil([&] { return peer.valueUnsubscribeRequestCount() == 1; })) << "the metadata fetch was not released";

    // the second value signal of the table gets the same blocks of samples, which the status signal must get once
    auto valueReader = buildStreamReader(findSignalByName(signals, "CH1.value"));
    auto secondReader = buildStreamReader(findSignalByName(signals, "CH1.second"));
    auto reader = daq::StreamReaderBuilder()
        .setSignal(statusSignal)
        .setValueReadType(daq::SampleType::UInt64)
        .setDomainReadType(daq::SampleType::Int64)
        .setSkipEvents(true)
        .build();

    // the fake sends 100 samples per block and changes the status after the third block that follows the subscribe at the latest
    std::vector<std::uint64_t> values(600);
    std::vector<std::int64_t> domain(600);
    SizeT count = 600;
    reader.readWithDomain(values.data(), domain.data(), &count, 10000);

    ASSERT_EQ(count, 600u);
    EXPECT_EQ(domain[599] - domain[0], 599);
    EXPECT_EQ(values.front(), 2u);
    EXPECT_EQ(values.back(), 5u);
    const auto change = std::adjacent_find(values.begin(), values.end(), std::not_equal_to<>());
    ASSERT_NE(change, values.end());
    EXPECT_EQ((change - values.begin() + 1) % 100, 0) << "the change is not at the start of a block";
    EXPECT_EQ(std::adjacent_find(change + 1, values.end(), std::not_equal_to<>()), values.end());
    EXPECT_EQ(readDomain(secondReader, 1, 3s).size(), 1u) << "the second value signal does not stream";
}

// An openDAQ LT server sends a constant-rule value with the samples it holds for, so the signal is read without any other signal
TEST(ConstantRuleSignal, IsReadOnItsOwnFromAnOpenDaqServer)
{
    const auto timeDescriptor = DataDescriptorBuilder()
        .setSampleType(SampleType::Int64)
        .setRule(LinearDataRule(10, 0))
        .setTickResolution(Ratio(1, 1000))
        .setUnit(Unit("s", -1, "seconds", "time"))
        .setName("Time")
        .build();
    const auto statusDescriptor =
        DataDescriptorBuilder().setSampleType(SampleType::UInt64).setRule(ConstantDataRule()).setName("Status").build();

    const auto serverInstance = Instance("[[none]]");
    const auto context = serverInstance.getContext();
    const FolderConfigPtr folder = serverInstance.getRootDevice().getItem("Sig");
    const auto time = SignalWithDescriptor(context, timeDescriptor, folder, "Time");
    const auto status = SignalWithDescriptor(context, statusDescriptor, folder, "Status");
    status.setDomainSignal(time);
    folder.addItem(time);
    folder.addItem(status);

    auto config = PropertyObject();
    config.addProperty(BoolProperty(websocket_streaming::PROPERTY_ENABLE_WS_STREAMING_PORT_SERVER, True));
    config.addProperty(BoolProperty(websocket_streaming::PROPERTY_ENABLE_WS_CONTROL_PORT_SERVER, False));
    config.addProperty(IntProperty(websocket_streaming::PROPERTY_WS_STREAMING_PORT_SERVER, 7692));
    auto server = createWithImplementation<IServer, websocket_streaming::WsStreamingServer>(
        serverInstance.getRootDevice(), config, context);

    auto client = createClientInstance();
    auto device = connectDevice(client, 7692);
    auto reader = daq::StreamReaderBuilder()
        .setSignal(waitForSignal(device, "Status"))
        .setValueReadType(daq::SampleType::UInt64)
        .setDomainReadType(daq::SampleType::Int64)
        .setSkipEvents(true)
        .build();

    // each packet has 100 samples: the value 2, and the value 5 from its 60th sample on; those sent before the subscribe are lost
    std::vector<std::uint64_t> values(200);
    std::vector<std::int64_t> domain(200);
    SizeT read = 0;
    std::int64_t offset = 0;
    ASSERT_TRUE(waitUntil([&]
    {
        status.sendPacket(ConstantDataPacketWithDomain<std::uint64_t>(
            DataPacket(timeDescriptor, 100, offset), statusDescriptor, 100, 2, {{60, 5}}));
        offset += 1000;

        SizeT count = values.size() - read;
        reader.readWithDomain(values.data() + read, domain.data() + read, &count);
        return (read += count) == values.size();
    })) << "read " << read << " samples";

    EXPECT_EQ(domain[0] % 1000, 0);
    for (SizeT i = 0; i < read; ++i)
    {
        ASSERT_EQ(domain[i], domain[0] + 10 * static_cast<std::int64_t>(i)) << "sample " << i;
        ASSERT_EQ(values[i], i % 100 < 60 ? 2u : 5u) << "sample " << i;
    }

    reader.release();
    client.removeDevice(device);
    server.stop();
}

// A status signal is subscribed with the request for its value signal, which the device drops while it runs an unsubscribe (T100)
TEST_P(DeviceCompatibilityTest, StatusSubscribeRightAfterAnUnsubscribeGetsData)
{
    auto options = peerOptions();
    options.statusSignal = true;
    options.streamData = true;
    options.unsubscribeTakesEffectAfter = 40ms;
    FakeLtPeer peer(options);

    auto [instance, device, signals] = connectAndWaitForSignals(peer, 3);
    auto statusSignal = findSignalByName(signals, "CH1.status");
    ASSERT_TRUE(statusSignal.assigned());

    auto reader = buildStreamReader(statusSignal);
    ASSERT_EQ(readDomain(reader, 1, 10s).size(), 1u) << "the first subscribe got no data";

    // the next reader subscribes while the device still runs the unsubscribe of the released one, which sends 300 samples at most
    reader.release();
    reader = buildStreamReader(statusSignal);
    // a reader of the value signal that comes and goes meanwhile must not send the waiting subscribe early
    buildStreamReader(findSignalByName(signals, "CH1.value"));
    // a block of the old stream can still reach the new reader: a domain gap follows it, and a read stops there
    SizeT samples = 0;
    for (const auto deadline = std::chrono::steady_clock::now() + 3s; samples < 1000 && std::chrono::steady_clock::now() < deadline;)
        samples += readDomain(reader, 1000 - samples, 100ms).size();
    EXPECT_EQ(samples, 1000u) << "the subscribe sent during the unsubscribe was dropped";
}

// The device has one stream for a value signal and its status signal: the second one read joins it, the first one released leaves it open
TEST_P(DeviceCompatibilityTest, ValueSignalAndItsStatusSignalShareOneStream)
{
    auto options = peerOptions();
    options.statusSignal = true;
    options.streamData = true;
    FakeLtPeer peer(options);
    std::atomic<unsigned> statusUnsubscribeAcks{0};

    auto [instance, device, signals] = connectAndWaitForSignals(peer, 3);
    auto statusSignal = findSignalByName(signals, "CH1.status");
    ASSERT_TRUE(statusSignal.assigned());
    statusSignal.asPtr<IMirroredSignalConfig>().getOnUnsubscribeComplete() +=
        [&](MirroredSignalConfigPtr&, SubscriptionEventArgsPtr&) { ++statusUnsubscribeAcks; };

    auto statusReader = buildStreamReader(statusSignal);
    ASSERT_EQ(readDomain(statusReader, 1, 10s).size(), 1u) << "no data for the status signal";

    auto valueReader = buildStreamReader(findSignalByName(signals, "CH1.value"));
    EXPECT_EQ(readDomain(valueReader, 1, 3s).size(), 1u) << "no data for the value signal while its status signal is read";

    // the device sends no ack for the status signal, since the stream stays open
    statusReader.release();
    EXPECT_TRUE(waitUntil([&] { return statusUnsubscribeAcks == 1; }, 3s)) << "the status signal's unsubscribe is not acknowledged";
    EXPECT_EQ(peer.subscribeRequestCount(), 2u);    // the metadata fetch and the one stream
    EXPECT_EQ(peer.valueUnsubscribeRequestCount(), 1u);  // the release of the fetch subscription
}

// A signal the device never advertised is never reported unavailable either
TEST_P(DeviceCompatibilityTest, StatusSignalIsRemovedWithItsOwner)
{
    auto options = peerOptions();
    options.statusSignal = true;
    auto peer = std::make_unique<FakeLtPeer>(options);

    auto [instance, device, signals] = connectAndWaitForSignals(*peer, 3);
    ASSERT_TRUE(findSignalByName(signals, "CH1.status").assigned());

    // the connection closes, which makes every advertised signal unavailable
    peer.reset();

    const auto allSignals = [device = device] { return device.getSignals(search::Recursive(search::Any())); };
    EXPECT_TRUE(waitUntil([&] { return !findSignalByName(allSignals(), "CH1.value").assigned(); }));
    EXPECT_FALSE(findSignalByName(allSignals(), "CH1.status").assigned());
}

// Closing the connection must cancel a request the device has not answered yet, not wait for it
TEST_P(DeviceCompatibilityTest, ClosingDoesNotWaitForAnUnansweredRequest)
{
    auto options = peerOptions();
    options.requestDelay = 1h;  // the device never gets round to the metadata fetch's subscribe

    // a stalled runner slows one teardown; a missing cancel holds every one until the HTTP client's 30 s deadline
    auto fastest = std::chrono::milliseconds::max();
    for (int run = 0; run < 3 && fastest >= 1000ms; ++run)
    {
        FakeLtPeer peer(options);
        auto streaming = createStreaming(peer);
        static_cast<websocket_streaming::WsStreaming&>(*streaming.getObject()).connect();

        ASSERT_TRUE(waitUntil([&] { return peer.receivedRequestCount() >= 1; }))
            << "the metadata fetch's subscribe never reached the device, so the teardown time would prove nothing";

        const auto start = std::chrono::steady_clock::now();
        // the last reference: the destructor runs inside the measured interval
        ASSERT_EQ(streaming.detach()->releaseRef(), 0)
            << "Another reference keeps the streaming alive: its destructor did not run inside the measured "
               "interval, so the teardown time would prove nothing";
        fastest = std::min(fastest,
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start));
    }

    EXPECT_LT(fastest.count(), 1000);
}
