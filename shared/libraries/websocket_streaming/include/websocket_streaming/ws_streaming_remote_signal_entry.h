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

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <vector>

#include <opendaq/opendaq.h>

#include <boost/signals2/connection.hpp>

#include <ws-streaming/remote_signal.hpp>

#include <websocket_streaming/common.h>

BEGIN_NAMESPACE_OPENDAQ_WEBSOCKET_STREAMING

struct WsStreamingRemoteSignalEntry
{
    /**
     * The ws-streaming library's remote signal object. This object is created by ws-streaming
     * when the remote peer advertises a signal as 'available'. It is released (but not
     * necessarily destroyed, because it's a shared pointer) when the signal becomes 'unavailable'
     * or the connection closes.
     */
    wss::remote_signal_ptr ptr;

    /**
     * The current openDAQ descriptor for the signal. We generate this each time the signal's
     * metadata changes.
     */
    DataDescriptorPtr descriptor;

    /**
     * A pointer to the corresponding domain signal. When a signal's metadata changes, we inspect
     * the new metadata's "table ID." If this ID refers to a different signal that we already know
     * about, we update this value; otherwise, we set it to nullptr to indicate there is no known
     * associated domain signal.
     */
    std::shared_ptr<WsStreamingRemoteSignalEntry> domainEntry;

    /**
     * The last packet published for this signal. We must keep track of this in case this signal
     * is a domain signal referenced by another signal.
     */
    DataPacketPtr lastPacket;

    /**
     * A constant-rule signal's values, by the domain value from which each holds. They are sent with the domain packets
     * of the signal's table, and dropped once a later value holds at the start of such a packet.
     */
    std::map<std::int64_t, std::vector<std::uint8_t>> constantValues;

    /**
     * The domain value at which the last packet of a constant-rule signal ended. When several value signals share the
     * table, a server can send the data of one signal ahead of the other's, and the late one makes domain packets that
     * start before this; the constant-rule signal gets no packet for those.
     */
    std::optional<std::int64_t> constantSentUntil;

    /**
     * The status signal of this signal: a constant-rule signal whose data does not tell how many samples a value holds for,
     * so its packets are made with this value signal's data. It is either named by this signal with the relation type "status"
     * (T100, digiBOX: not advertised, streamed only with this signal), or the constant-rule signal of this signal's table
     * (HBK 3070: advertised, streamed on its own subscription).
     */
    std::shared_ptr<WsStreamingRemoteSignalEntry> statusEntry;

    /**
     * Set on a status signal: the signal whose subscription on the device streams it.
     */
    std::weak_ptr<WsStreamingRemoteSignalEntry> statusOf;

    boost::signals2::scoped_connection onSubscribed;        /**< An RAII tracker for the connection to the signal object's `on_subscribed` event. */
    boost::signals2::scoped_connection onMetadataChanged;   /**< An RAII tracker for the connection to the signal object's `on_metadata_changed` event. */
    boost::signals2::scoped_connection onDataReceived;      /**< An RAII tracker for the connection to the signal object's `on_data_received` event. */
    boost::signals2::scoped_connection onUnsubscribed;      /**< An RAII tracker for the connection to the signal object's `on_unsubscribed` event. */

    bool isPublished = false;
    bool isSubscribed = false;  /**< openDAQ's latest request: subscribe or unsubscribe. */
    bool ackPending = false;    /**< Set by each openDAQ request, cleared by the next ack of its kind; after back-to-back requests that ack can answer an earlier one. */
    bool subscribeHeld = false; /**< The subscribe is not sent yet: the unsubscribe ack before it, or openDAQ's next request, sends it. */
    bool fetching = false;      /**< The subscription that fetches the signal's metadata is open. */
    bool isDomain = false;      /**< Another signal uses this one as its domain signal. */
    bool advertised = false;    /**< The device lists the signal as available, so it has a subscription of its own. */
    bool streamAckPending = false; /**< A subscribe of the signal was sent to the device, and the device has not acked it yet. */
    bool streamStarted = false; /**< startStream() started the signal's subscription on the device, and stopStream() has not stopped it. */
};

END_NAMESPACE_OPENDAQ_WEBSOCKET_STREAMING
