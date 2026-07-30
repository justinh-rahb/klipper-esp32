// Experimental framed ESP-NOW discovery and heartbeat link.
//
// This deliberately runs beside the wired Klipper console. It proves radio
// initialization, peer discovery, frame validation, unicast delivery, and
// protocol-level acknowledgements before the radio is trusted as a transport.
//
// Copyright (C) 2026 Justin Hayes <justinh@rahb.ca>
//
// This file may be distributed under the terms of the GNU GPLv3 license.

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
#include "freertos/task.h"
#include "nvs_flash.h"
#include "sched.h"
#include "transport_frame.h"

#define ESPNOW_EVENT_QUEUE_LENGTH 8
#define ESPNOW_TASK_STACK_SIZE 4096
#define ESPNOW_TASK_PRIORITY 5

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
    uint32_t rx_errors;
    uint32_t queue_drops;
    int32_t last_rssi;
};

static QueueHandle_t event_queue;
static portMUX_TYPE link_lock = portMUX_INITIALIZER_UNLOCKED;
static struct espnow_stats link_stats;
static uint8_t discovered_peer_mac[ESP_NOW_ETH_ALEN];
static bool discovered_peer;
static uint16_t next_sequence;
static uint16_t last_data_sequence;
static uint16_t last_received_sequence;
static bool last_received_valid;
#if CONFIG_KLIPPER_ESPNOW_ROLE_COORDINATOR
static uint32_t pending_ping_token;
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
    uint8_t encoded[TRANSPORT_FRAME_ENCODED_MAX];
    int encoded_length = transport_frame_encode(
        encoded, sizeof(encoded), &frame);
    if (encoded_length < 0)
        return encoded_length;

    esp_err_t result = esp_now_send(mac, encoded, encoded_length);
    if (result != ESP_OK) {
        stats_increment(&link_stats.tx_failed);
        return -result;
    }

    if (type != TRANSPORT_FRAME_ACK)
        last_data_sequence = frame.sequence;
    stats_increment(&link_stats.tx_frames);
    return 0;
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
        if (frame->acknowledgement == last_data_sequence)
            stats_increment(&link_stats.rx_acknowledgements);
        return;
    }

    if (frame->type == TRANSPORT_FRAME_DATA) {
        stats_increment(&link_stats.rx_data);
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
            send_frame(event->source_mac, TRANSPORT_FRAME_DATA,
                       TRANSPORT_FRAME_ACK_REQUIRED, frame->source, 0,
                       frame->payload, frame->payload_length);
#endif
        }
    }

    bool duplicate = last_received_valid
                     && frame->sequence == last_received_sequence;
    last_received_sequence = frame->sequence;
    last_received_valid = true;
    if (duplicate)
        stats_increment(&link_stats.rx_duplicates);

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
        if (xQueueReceive(event_queue, &event, pdMS_TO_TICKS(50)) == pdTRUE)
            process_event(&event);

        TickType_t now = xTaskGetTickCount();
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
            bool send_ping;
            portENTER_CRITICAL(&link_lock);
            send_ping = have_peer && ping_pending;
            ping_token = pending_ping_token;
            if (send_ping)
                ping_pending = false;
            portEXIT_CRITICAL(&link_lock);
            if (send_ping) {
                uint8_t payload[sizeof(ping_token)] = {
                    ping_token,
                    ping_token >> 8,
                    ping_token >> 16,
                    ping_token >> 24,
                };
                send_frame(destination_mac, TRANSPORT_FRAME_DATA,
                           TRANSPORT_FRAME_ACK_REQUIRED, REMOTE_PEER_ID, 0,
                           payload, sizeof(payload));
            }
#endif
        }

        if (now - last_send < pdMS_TO_TICKS(CONFIG_KLIPPER_ESPNOW_HEARTBEAT_MS))
            continue;
        last_send = now;

        if (have_peer) {
            send_frame(destination_mac, TRANSPORT_FRAME_HEARTBEAT,
                       TRANSPORT_FRAME_ACK_REQUIRED, REMOTE_PEER_ID, 0,
                       NULL, 0);
        } else {
            send_frame(broadcast_mac, TRANSPORT_FRAME_HELLO, 0,
                       TRANSPORT_PEER_BROADCAST, 0, NULL, 0);
        }
    }
}

void
espnow_link_init(void)
{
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
    if (!event_queue) {
        shutdown("Unable to allocate ESP-NOW event queue");
        return;
    }

    ESP_ERROR_CHECK(esp_now_init());
    ESP_ERROR_CHECK(esp_now_register_send_cb(espnow_send_callback));
    ESP_ERROR_CHECK(esp_now_register_recv_cb(espnow_receive_callback));
    ESP_ERROR_CHECK(add_peer(broadcast_mac));

    BaseType_t result = xTaskCreatePinnedToCore(
        espnow_link_task, "espnow_link", ESPNOW_TASK_STACK_SIZE, NULL,
        ESPNOW_TASK_PRIORITY, NULL,
        CONFIG_FREERTOS_NUMBER_OF_CORES > 1 ? 1 : 0);
    if (result != pdPASS) {
        shutdown("Unable to create ESP-NOW link task");
        return;
    }
}
DECL_INIT(espnow_link_init);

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

#if CONFIG_KLIPPER_ESPNOW_ROLE_COORDINATOR
void
command_espnow_ping(uint32_t *args)
{
    portENTER_CRITICAL(&link_lock);
    pending_ping_token = args[0];
    ping_pending = true;
    last_pong_valid = false;
    portEXIT_CRITICAL(&link_lock);
}
DECL_COMMAND_FLAGS(command_espnow_ping, HF_IN_SHUTDOWN,
                   "espnow_ping token=%u");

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
