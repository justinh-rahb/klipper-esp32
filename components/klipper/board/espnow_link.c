// Experimental framed ESP-NOW discovery, reliable DATA link, and byte stream.
//
// Diagnostic profiles run this beside the wired Klipper console. Stream
// profiles use it as the console itself or behind a transparent USB bridge.
//
// Copyright (C) 2026 Justin Hayes <justinh@rahb.ca>
//
// This file may be distributed under the terms of the GNU GPLv3 license.

#include <errno.h>
#include <stdbool.h>
#include <string.h>

#include "autoconf.h"
#include "command.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_now.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "sched.h"
#include "espnow_link.h"
#include "transport_frame.h"

#define ESPNOW_EVENT_QUEUE_LENGTH 8
#define ESPNOW_TASK_STACK_SIZE 4096
#define ESPNOW_TASK_PRIORITY 5
#if CONFIG_KLIPPER_ESPNOW_STREAM
#define ESPNOW_TASK_POLL_MS 2
#else
#define ESPNOW_TASK_POLL_MS 50
#endif

#if CONFIG_KLIPPER_ESPNOW_ROLE_COORDINATOR
#define LOCAL_PEER_ID TRANSPORT_PEER_COORDINATOR
#define REMOTE_PEER_ID 1
#define ESPNOW_ROLE_VALUE 1
#else
#define LOCAL_PEER_ID 1
#define REMOTE_PEER_ID TRANSPORT_PEER_COORDINATOR
#define ESPNOW_ROLE_VALUE 2
#endif

DECL_CONSTANT("ESPNOW_ROLE", ESPNOW_ROLE_VALUE);
DECL_CONSTANT("ESPNOW_CHANNEL", CONFIG_KLIPPER_ESPNOW_CHANNEL);
DECL_CONSTANT("ESPNOW_ACK_TIMEOUT_MS", CONFIG_KLIPPER_ESPNOW_ACK_TIMEOUT_MS);
DECL_CONSTANT("ESPNOW_MAX_RETRIES", CONFIG_KLIPPER_ESPNOW_MAX_RETRIES);
#if CONFIG_KLIPPER_ESPNOW_STREAM
DECL_CONSTANT("ESPNOW_STREAM", 1);
#else
DECL_CONSTANT("ESPNOW_STREAM", 0);
#endif

struct espnow_event {
    struct transport_frame frame;
    uint8_t source_mac[ESP_NOW_ETH_ALEN];
    int8_t rssi;
};

struct espnow_stats {
    uint32_t tx_frames;
    uint32_t tx_delivered;
    uint32_t tx_failed;
    uint32_t rx_frames;
    uint32_t rx_acknowledgements;
    uint32_t rx_data;
    uint32_t rx_duplicates;
    uint32_t tx_retries;
    uint32_t tx_timeouts;
    uint32_t tx_busy;
    uint32_t rx_unmatched_acknowledgements;
    uint32_t rx_errors;
    uint32_t queue_drops;
    int32_t last_rssi;
};

struct reliable_transmit {
    struct transport_frame frame;
    uint8_t destination_mac[ESP_NOW_ETH_ALEN];
    TickType_t deadline;
    uint8_t retries;
    bool active;
};

static QueueHandle_t event_queue;
#if CONFIG_KLIPPER_ESPNOW_STREAM
static StreamBufferHandle_t stream_receive_buffer;
static StreamBufferHandle_t stream_transmit_buffer;
#endif
static portMUX_TYPE link_lock = portMUX_INITIALIZER_UNLOCKED;
static struct espnow_stats link_stats;
static uint8_t discovered_peer_mac[ESP_NOW_ETH_ALEN];
static bool discovered_peer;
static uint16_t next_sequence;
static uint16_t last_received_data_sequence;
static bool last_received_data_valid;
static struct reliable_transmit reliable_tx;
static bool link_started;
#if CONFIG_KLIPPER_ESPNOW_ROLE_COORDINATOR
static uint32_t pending_ping_token;
static uint16_t pending_ping_destination;
static bool ping_pending;
static uint32_t last_pong_token;
static bool last_pong_valid;
#endif

static const uint8_t broadcast_mac[ESP_NOW_ETH_ALEN] = {
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff
};

static void
stats_increment(uint32_t *value)
{
    portENTER_CRITICAL(&link_lock);
    (*value)++;
    portEXIT_CRITICAL(&link_lock);
}

static void
espnow_send_callback(const uint8_t *mac, esp_now_send_status_t status)
{
    (void)mac;
    if (status == ESP_NOW_SEND_SUCCESS)
        stats_increment(&link_stats.tx_delivered);
    else
        stats_increment(&link_stats.tx_failed);
}

static void
espnow_receive_callback(const esp_now_recv_info_t *info, const uint8_t *data,
                        int data_length)
{
    if (!info || !info->src_addr || !data || data_length <= 0
        || data_length > TRANSPORT_FRAME_ENCODED_MAX) {
        stats_increment(&link_stats.rx_errors);
        return;
    }

    struct espnow_event event = {};
    int result = transport_frame_decode(&event.frame, data, data_length);
    if (result != TRANSPORT_FRAME_OK) {
        stats_increment(&link_stats.rx_errors);
        return;
    }

    memcpy(event.source_mac, info->src_addr, sizeof(event.source_mac));
    event.rssi = info->rx_ctrl ? info->rx_ctrl->rssi : 0;
    if (xQueueSend(event_queue, &event, 0) != pdTRUE)
        stats_increment(&link_stats.queue_drops);
}

static esp_err_t
add_peer(const uint8_t *mac)
{
    if (esp_now_is_peer_exist(mac))
        return ESP_OK;

    esp_now_peer_info_t peer = {
        .channel = CONFIG_KLIPPER_ESPNOW_CHANNEL,
        .ifidx = WIFI_IF_STA,
        .encrypt = false,
    };
    memcpy(peer.peer_addr, mac, ESP_NOW_ETH_ALEN);
    return esp_now_add_peer(&peer);
}

static int
transmit_frame(const uint8_t *mac, const struct transport_frame *frame)
{
    uint8_t encoded[TRANSPORT_FRAME_ENCODED_MAX];
    int encoded_length = transport_frame_encode(
        encoded, sizeof(encoded), frame);
    if (encoded_length < 0)
        return encoded_length;

    esp_err_t result = esp_now_send(mac, encoded, encoded_length);
    if (result != ESP_OK) {
        stats_increment(&link_stats.tx_failed);
        return -result;
    }

    stats_increment(&link_stats.tx_frames);
    return 0;
}

static int
send_frame(const uint8_t *mac, uint8_t type, uint8_t flags,
           uint16_t destination, uint16_t acknowledgement,
           const uint8_t *payload, uint8_t payload_length)
{
    struct transport_frame frame = {
        .type = type,
        .flags = flags,
        .source = LOCAL_PEER_ID,
        .destination = destination,
        .sequence = next_sequence++,
        .acknowledgement = acknowledgement,
        .payload_length = payload_length,
    };
    if (payload_length)
        memcpy(frame.payload, payload, payload_length);
    return transmit_frame(mac, &frame);
}

static int
send_reliable_data(const uint8_t *mac, uint16_t destination,
                   const uint8_t *payload, uint8_t payload_length,
                   TickType_t now)
{
    if (reliable_tx.active) {
        stats_increment(&link_stats.tx_busy);
        return -1;
    }

    reliable_tx.frame = (struct transport_frame) {
        .type = TRANSPORT_FRAME_DATA,
        .flags = TRANSPORT_FRAME_ACK_REQUIRED,
        .source = LOCAL_PEER_ID,
        .destination = destination,
        .sequence = next_sequence++,
        .payload_length = payload_length,
    };
    if (payload_length)
        memcpy(reliable_tx.frame.payload, payload, payload_length);
    memcpy(reliable_tx.destination_mac, mac, ESP_NOW_ETH_ALEN);
    reliable_tx.deadline = now + pdMS_TO_TICKS(
        CONFIG_KLIPPER_ESPNOW_ACK_TIMEOUT_MS);
    reliable_tx.retries = 0;
    reliable_tx.active = true;
    // Once accepted into the reliable slot, an immediate radio submission
    // failure is handled by the same bounded retry schedule as a lost ACK.
    transmit_frame(reliable_tx.destination_mac, &reliable_tx.frame);
    return 0;
}

static void
service_reliable_transmit(TickType_t now)
{
    if (!reliable_tx.active
        || (int32_t)(now - reliable_tx.deadline) < 0)
        return;

    if (reliable_tx.retries >= CONFIG_KLIPPER_ESPNOW_MAX_RETRIES) {
        reliable_tx.active = false;
        stats_increment(&link_stats.tx_timeouts);
        return;
    }

    reliable_tx.retries++;
    reliable_tx.frame.flags |= TRANSPORT_FRAME_RETRANSMIT;
    reliable_tx.deadline = now + pdMS_TO_TICKS(
        CONFIG_KLIPPER_ESPNOW_ACK_TIMEOUT_MS);
    stats_increment(&link_stats.tx_retries);
    transmit_frame(reliable_tx.destination_mac, &reliable_tx.frame);
}

static void
process_event(const struct espnow_event *event)
{
    const struct transport_frame *frame = &event->frame;
    if (frame->source != REMOTE_PEER_ID
        || (frame->destination != LOCAL_PEER_ID
            && frame->destination != TRANSPORT_PEER_BROADCAST))
        return;

    if (add_peer(event->source_mac) != ESP_OK) {
        stats_increment(&link_stats.rx_errors);
        return;
    }

    portENTER_CRITICAL(&link_lock);
    memcpy(discovered_peer_mac, event->source_mac, ESP_NOW_ETH_ALEN);
    discovered_peer = true;
    link_stats.rx_frames++;
    link_stats.last_rssi = event->rssi;
    portEXIT_CRITICAL(&link_lock);

    if (frame->type == TRANSPORT_FRAME_ACK) {
        if (reliable_tx.active
            && frame->acknowledgement == reliable_tx.frame.sequence) {
            reliable_tx.active = false;
            stats_increment(&link_stats.rx_acknowledgements);
        } else {
            stats_increment(&link_stats.rx_unmatched_acknowledgements);
        }
        return;
    }

    if (frame->type == TRANSPORT_FRAME_DATA) {
        bool duplicate = last_received_data_valid
                         && frame->sequence == last_received_data_sequence;
        if (duplicate) {
            stats_increment(&link_stats.rx_duplicates);
            if (frame->flags & TRANSPORT_FRAME_ACK_REQUIRED)
                send_frame(event->source_mac, TRANSPORT_FRAME_ACK, 0,
                           frame->source, frame->sequence, NULL, 0);
            return;
        }

#if CONFIG_KLIPPER_ESPNOW_STREAM
        if (xStreamBufferSpacesAvailable(stream_receive_buffer)
            < frame->payload_length
            || xStreamBufferSend(stream_receive_buffer, frame->payload,
                                 frame->payload_length, 0)
                   != frame->payload_length) {
            stats_increment(&link_stats.queue_drops);
            return;
        }
#endif

        last_received_data_sequence = frame->sequence;
        last_received_data_valid = true;
        if (frame->flags & TRANSPORT_FRAME_ACK_REQUIRED)
            send_frame(event->source_mac, TRANSPORT_FRAME_ACK, 0,
                       frame->source, frame->sequence, NULL, 0);
        stats_increment(&link_stats.rx_data);

#if !CONFIG_KLIPPER_ESPNOW_STREAM
        if (frame->payload_length == sizeof(uint32_t)) {
#if CONFIG_KLIPPER_ESPNOW_ROLE_COORDINATOR
            uint32_t token = ((uint32_t)frame->payload[0])
                             | ((uint32_t)frame->payload[1] << 8)
                             | ((uint32_t)frame->payload[2] << 16)
                             | ((uint32_t)frame->payload[3] << 24);
            portENTER_CRITICAL(&link_lock);
            last_pong_token = token;
            last_pong_valid = true;
            portEXIT_CRITICAL(&link_lock);
#else
            send_reliable_data(event->source_mac, frame->source,
                               frame->payload, frame->payload_length,
                               xTaskGetTickCount());
#endif
        }
#endif
        return;
    }

    if (frame->flags & TRANSPORT_FRAME_ACK_REQUIRED)
        send_frame(event->source_mac, TRANSPORT_FRAME_ACK, 0, frame->source,
                   frame->sequence, NULL, 0);
}

static void
espnow_link_task(void *unused)
{
    (void)unused;
    TickType_t last_send = 0;

    for (;;) {
        struct espnow_event event;
        if (xQueueReceive(event_queue, &event,
                          pdMS_TO_TICKS(ESPNOW_TASK_POLL_MS)) == pdTRUE)
            process_event(&event);

        TickType_t now = xTaskGetTickCount();
        service_reliable_transmit(now);

        uint8_t destination_mac[ESP_NOW_ETH_ALEN];
        bool have_peer;
        portENTER_CRITICAL(&link_lock);
        have_peer = discovered_peer;
        memcpy(destination_mac, discovered_peer_mac,
               sizeof(destination_mac));
        portEXIT_CRITICAL(&link_lock);

        if (have_peer) {
#if CONFIG_KLIPPER_ESPNOW_ROLE_COORDINATOR
            uint32_t ping_token;
            uint16_t ping_destination;
            bool send_ping;
            portENTER_CRITICAL(&link_lock);
            send_ping = ping_pending && !reliable_tx.active;
            ping_token = pending_ping_token;
            ping_destination = pending_ping_destination;
            portEXIT_CRITICAL(&link_lock);
            if (send_ping) {
                uint8_t payload[sizeof(ping_token)] = {
                    ping_token,
                    ping_token >> 8,
                    ping_token >> 16,
                    ping_token >> 24,
                };
                if (!send_reliable_data(
                        destination_mac, ping_destination, payload,
                        sizeof(payload), now)) {
                    portENTER_CRITICAL(&link_lock);
                    ping_pending = false;
                    portEXIT_CRITICAL(&link_lock);
                }
            }
#endif
        }

#if CONFIG_KLIPPER_ESPNOW_STREAM
        if (have_peer && !reliable_tx.active) {
            uint8_t payload[TRANSPORT_FRAME_PAYLOAD_MAX];
            size_t payload_length = xStreamBufferReceive(
                stream_transmit_buffer, payload, sizeof(payload), 0);
            if (payload_length)
                send_reliable_data(destination_mac, REMOTE_PEER_ID, payload,
                                   payload_length, now);
        }
#endif

        if (now - last_send < pdMS_TO_TICKS(CONFIG_KLIPPER_ESPNOW_HEARTBEAT_MS))
            continue;
        last_send = now;

        if (have_peer) {
            send_frame(destination_mac, TRANSPORT_FRAME_HEARTBEAT,
                       0, REMOTE_PEER_ID, 0, NULL, 0);
        } else {
            send_frame(broadcast_mac, TRANSPORT_FRAME_HELLO, 0,
                       TRANSPORT_PEER_BROADCAST, 0, NULL, 0);
        }
    }
}

int
espnow_link_start(void)
{
    if (link_started)
        return 0;

    ESP_ERROR_CHECK(nvs_flash_init());
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    wifi_init_config_t wifi_config = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&wifi_config));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
    ESP_ERROR_CHECK(esp_wifi_set_channel(
        CONFIG_KLIPPER_ESPNOW_CHANNEL, WIFI_SECOND_CHAN_NONE));

    event_queue = xQueueCreate(ESPNOW_EVENT_QUEUE_LENGTH,
                               sizeof(struct espnow_event));
    if (!event_queue)
        return -ENOMEM;

#if CONFIG_KLIPPER_ESPNOW_STREAM
    stream_receive_buffer = xStreamBufferCreate(
        CONFIG_KLIPPER_ESPNOW_STREAM_BUFFER_SIZE, 1);
    stream_transmit_buffer = xStreamBufferCreate(
        CONFIG_KLIPPER_ESPNOW_STREAM_BUFFER_SIZE, 1);
    if (!stream_receive_buffer || !stream_transmit_buffer)
        return -ENOMEM;
#endif

    ESP_ERROR_CHECK(esp_now_init());
    ESP_ERROR_CHECK(esp_now_register_send_cb(espnow_send_callback));
    ESP_ERROR_CHECK(esp_now_register_recv_cb(espnow_receive_callback));
    ESP_ERROR_CHECK(add_peer(broadcast_mac));

    BaseType_t result = xTaskCreatePinnedToCore(
        espnow_link_task, "espnow_link", ESPNOW_TASK_STACK_SIZE, NULL,
        ESPNOW_TASK_PRIORITY, NULL,
        CONFIG_FREERTOS_NUMBER_OF_CORES > 1 ? 1 : 0);
    if (result != pdPASS)
        return -ENOMEM;

    link_started = true;
    return 0;
}

void
espnow_link_init(void)
{
    if (espnow_link_start())
        shutdown("Unable to start ESP-NOW link");
}
DECL_INIT(espnow_link_init);

int
espnow_stream_read(uint8_t *buffer, size_t length)
{
#if CONFIG_KLIPPER_ESPNOW_STREAM
    if (!stream_receive_buffer)
        return -ENODEV;
    return xStreamBufferReceive(stream_receive_buffer, buffer, length, 0);
#else
    (void)buffer;
    (void)length;
    return -ENOTSUP;
#endif
}

int
espnow_stream_write(const uint8_t *buffer, size_t length)
{
#if CONFIG_KLIPPER_ESPNOW_STREAM
    if (!stream_transmit_buffer)
        return -ENODEV;
    return xStreamBufferSend(stream_transmit_buffer, buffer, length,
                             pdMS_TO_TICKS(50));
#else
    (void)buffer;
    (void)length;
    return -ENOTSUP;
#endif
}

void
command_query_espnow(uint32_t *args)
{
    (void)args;
    struct espnow_stats snapshot;
    bool peer;

    portENTER_CRITICAL(&link_lock);
    snapshot = link_stats;
    peer = discovered_peer;
    portEXIT_CRITICAL(&link_lock);

    sendf("espnow_status peer=%c tx=%u delivered=%u failed=%u rx=%u ack=%u "
          "data=%u duplicates=%u errors=%u drops=%u rssi=%i",
          peer, snapshot.tx_frames, snapshot.tx_delivered,
          snapshot.tx_failed, snapshot.rx_frames,
          snapshot.rx_acknowledgements, snapshot.rx_data,
          snapshot.rx_duplicates, snapshot.rx_errors, snapshot.queue_drops,
          snapshot.last_rssi);
}
DECL_COMMAND_FLAGS(command_query_espnow, HF_IN_SHUTDOWN, "query_espnow");

void
command_query_espnow_reliability(uint32_t *args)
{
    (void)args;
    struct espnow_stats snapshot;
    portENTER_CRITICAL(&link_lock);
    snapshot = link_stats;
    portEXIT_CRITICAL(&link_lock);
    sendf("espnow_reliability retries=%u timeouts=%u busy=%u unmatched=%u",
          snapshot.tx_retries, snapshot.tx_timeouts, snapshot.tx_busy,
          snapshot.rx_unmatched_acknowledgements);
}
DECL_COMMAND_FLAGS(command_query_espnow_reliability, HF_IN_SHUTDOWN,
                   "query_espnow_reliability");

#if CONFIG_KLIPPER_ESPNOW_ROLE_COORDINATOR
static void
queue_ping(uint32_t token, uint16_t destination)
{
    portENTER_CRITICAL(&link_lock);
    if (ping_pending) {
        link_stats.tx_busy++;
    } else {
        pending_ping_token = token;
        pending_ping_destination = destination;
        ping_pending = true;
        last_pong_valid = false;
    }
    portEXIT_CRITICAL(&link_lock);
}

void
command_espnow_ping(uint32_t *args)
{
    queue_ping(args[0], REMOTE_PEER_ID);
}
DECL_COMMAND_FLAGS(command_espnow_ping, HF_IN_SHUTDOWN,
                   "espnow_ping token=%u");

void
command_espnow_timeout_probe(uint32_t *args)
{
    // Use the discovered peer's MAC but an unassigned logical destination.
    // Link-layer delivery succeeds; protocol-level acknowledgement must not.
    queue_ping(args[0], REMOTE_PEER_ID + 1);
}
DECL_COMMAND_FLAGS(command_espnow_timeout_probe, HF_IN_SHUTDOWN,
                   "espnow_timeout_probe token=%u");

void
command_query_espnow_ping(uint32_t *args)
{
    (void)args;
    uint32_t token;
    bool received;
    portENTER_CRITICAL(&link_lock);
    token = last_pong_token;
    received = last_pong_valid;
    portEXIT_CRITICAL(&link_lock);
    sendf("espnow_ping_status token=%u received=%c", token, received);
}
DECL_COMMAND_FLAGS(command_query_espnow_ping, HF_IN_SHUTDOWN,
                   "query_espnow_ping");
#endif
