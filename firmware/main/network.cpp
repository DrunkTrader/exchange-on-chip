#include "network.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cinttypes>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>

#include "driver/temperature_sensor.h"
#include "esp_err.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_transport.h"
#include "esp_transport_ssl.h"
#include "esp_transport_ws.h"
#include "esp_websocket_client.h"
#include "esp_wifi.h"
#include "exchange/messages.hpp"
#include "exchange/spsc_queue.hpp"
#include "freertos/semphr.h"
#include "lwip/sockets.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

using namespace exchange;

namespace network {
namespace {

constexpr const char* kTag = "relay";
constexpr int kNetworkCore = 0;
constexpr const char* kRelayPath = "/chip";
constexpr const char* kRelayName = "exchange-relay";  // the name in the relay's certificate
constexpr std::uint32_t kInternal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
// The WebSocket client closes the connection when a send times out. One lost packet can take TCP a
// few seconds to repair, so a short timeout would turn it into a reconnect.
constexpr TickType_t kSendTimeout = pdMS_TO_TICKS(10'000);

ChipSession* session;
// The WebSocket's task and the sender task, both on core 0, take turns with the session. The engine
// on core 1 never waits for this lock.
SemaphoreHandle_t session_lock;
struct Lock {
    Lock() { xSemaphoreTake(session_lock, portMAX_DELAY); }
    ~Lock() { xSemaphoreGive(session_lock); }
};

TaskHandle_t engine_task;
TaskHandle_t sender;
esp_websocket_client_handle_t client;
esp_transport_handle_t transport;
temperature_sensor_handle_t thermometer;
SpscQueue<Stats, 2> reports;             // from core 1
std::atomic<bool> protocol_error;        // the sender must close the connection

std::string read_setting(const char* space, const char* key) {
    nvs_handle_t settings;
    std::size_t size = 0;
    ESP_ERROR_CHECK(nvs_open(space, NVS_READONLY, &settings));  // fails before provision.py
    ESP_ERROR_CHECK(nvs_get_str(settings, key, nullptr, &size));
    std::string value(size, '\0');
    ESP_ERROR_CHECK(nvs_get_str(settings, key, value.data(), &size));
    nvs_close(settings);
    value.pop_back();  // the final zero, which std::string adds by itself
    return value;
}

// Those Wi-Fi fields need no final zero when full.
template <std::size_t N> void copy_setting(const char* key, std::uint8_t (&field)[N]) {
    const std::string value = read_setting("wifi", key);
    std::memcpy(field, value.data(), std::min(value.size(), N));
}

void on_wifi(void*, esp_event_base_t, std::int32_t id, void* data) {
    if (id == WIFI_EVENT_STA_CONNECTED) {
        ESP_LOGI(kTag, "Wi-Fi joined %" PRIu32 " ms after the start", esp_log_timestamp());
    } else if (id == WIFI_EVENT_STA_DISCONNECTED) {
        const auto* event = static_cast<const wifi_event_sta_disconnected_t*>(data);
        ESP_LOGW(kTag, "no Wi-Fi, reason %d, trying again", static_cast<int>(event->reason));
        esp_wifi_connect();
    } else if (id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    }
}

// Only the first address starts the client. After that it reconnects by itself, and starting it
// again returns an error that means nothing.
void on_address(void*, esp_event_base_t, std::int32_t, void*) {
    esp_websocket_client_start(client);
}

// A frame can arrive in several parts. Collects them and hands over whole frames.
void on_data(const esp_websocket_event_data_t& part) {
    static std::array<std::uint8_t, kMaxFrame> frame;
    if (part.op_code != WS_TRANSPORT_OPCODES_BINARY) return;
    const auto offset = static_cast<std::size_t>(part.payload_offset);
    const auto length = static_cast<std::size_t>(part.data_len);
    const auto total = static_cast<std::size_t>(part.payload_len);
    if (total > frame.size() || offset + length > total) {
        protocol_error = true;
    } else {
        std::memcpy(frame.data() + offset, part.data_ptr, length);
        if (offset + length < total) return;
        Lock lock;
        if (!session->receive({frame.data(), total})) protocol_error = true;
    }
    xTaskNotifyGive(engine_task);  // commands arrived, or events were confirmed
    xTaskNotifyGive(sender);       // the Hello may have opened the way for waiting events
}

void on_websocket(void*, esp_event_base_t, std::int32_t id, void* data) {
    if (id == WEBSOCKET_EVENT_CONNECTED) {
        // The client writes the header and the body of a message separately. Without this, TCP
        // holds the body back until the relay has confirmed the header.
        const int on = 1;
        setsockopt(esp_transport_get_socket(transport), IPPROTO_TCP, TCP_NODELAY, &on, sizeof on);
        Lock lock;
        session->connected();
        protocol_error = false;
        ESP_LOGI(kTag, "connected %" PRIu32 " ms after the start", esp_log_timestamp());
        xTaskNotifyGive(sender);
    } else if (id == WEBSOCKET_EVENT_DISCONNECTED || id == WEBSOCKET_EVENT_CLOSED) {
        Lock lock;
        session->disconnected();
        ESP_LOGW(kTag, "connection lost");
    } else if (id == WEBSOCKET_EVENT_DATA) {
        on_data(*static_cast<const esp_websocket_event_data_t*>(data));
    }
}

bool send(std::span<const std::uint8_t> frame) {
    const int size = static_cast<int>(frame.size());
    return esp_websocket_client_send_bin(client, reinterpret_cast<const char*>(frame.data()), size,
                                         kSendTimeout) == size;
}

void send_report(std::span<std::uint8_t, kMaxFrame> buffer) {
    Stats stats = reports[reports.begin()];
    reports.release(reports.begin() + 1);
    float celsius = 0;
    temperature_sensor_get_celsius(thermometer, &celsius);
    wifi_ap_record_t access_point{};
    esp_wifi_sta_get_ap_info(&access_point);
    stats.uptime_s = static_cast<std::uint32_t>(esp_timer_get_time() / 1'000'000);
    stats.free_ram = heap_caps_get_free_size(kInternal);
    stats.min_free_ram = heap_caps_get_minimum_free_size(kInternal);
    stats.temperature_tenths = static_cast<std::int16_t>(celsius * 10);
    stats.signal_dbm = access_point.rssi;
    FrameWriter writer{buffer};
    writer.add(0, stats);
    {
        Lock lock;
        if (!session->ready()) return;
    }
    send(writer.frame());
}

// The only task that sends, so frames cannot get mixed up.
void sender_task(void*) {
    static std::array<std::uint8_t, kMaxFrame> buffer;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        if (protocol_error.exchange(false)) {
            ESP_LOGE(kTag, "the relay broke the protocol, closing the connection");
            esp_websocket_client_close(client, pdMS_TO_TICKS(1000));
        }
        for (;;) {
            std::span<const std::uint8_t> frame;
            {
                Lock lock;
                frame = session->next_frame(buffer);
            }
            // After a failed send the client closes the connection. The next Hello says which
            // events arrived.
            if (frame.empty() || !send(frame)) break;
        }
        if (reports.end() != reports.begin()) send_report(buffer);
    }
}

void start_wifi() {
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();
    const wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi, nullptr));
    ESP_ERROR_CHECK(
        esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_address, nullptr));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));  // no second copy of the password
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    wifi_config_t config{};
    copy_setting("ssid", config.sta.ssid);
    copy_setting("password", config.sta.password);
    config.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &config));
    ESP_ERROR_CHECK(esp_wifi_start());
    // Power saving lets the radio sleep between beacons, which delays incoming messages.
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
}

void create_websocket() {
    // Kept for as long as the program runs, because the transport only keeps pointers.
    static const std::string host = read_setting("relay", "host");
    const std::string port = read_setting("relay", "port");
    static const std::string certificate = read_setting("relay", "cert");
    static const std::string headers =
        "Authorization: Bearer " + read_setting("relay", "token") + "\r\n";

    // Built here and not by the client, which would hide the socket that needs TCP_NODELAY.
    // Trusts exactly one certificate: the relay's own.
    esp_transport_handle_t tls = esp_transport_ssl_init();
    ESP_ERROR_CHECK(tls ? ESP_OK : ESP_ERR_NO_MEM);
    esp_transport_ssl_set_cert_data(tls, certificate.c_str(), static_cast<int>(certificate.size()));
    esp_transport_ssl_set_common_name(tls, kRelayName);
    transport = esp_transport_ws_init(tls);
    ESP_ERROR_CHECK(transport ? ESP_OK : ESP_ERR_NO_MEM);
    esp_transport_ws_config_t websocket{};
    websocket.ws_path = kRelayPath;
    websocket.headers = headers.c_str();
    websocket.propagate_control_frames = true;  // the client must see the answers to its pings
    ESP_ERROR_CHECK(esp_transport_ws_set_config(transport, &websocket));

    esp_websocket_client_config_t config{};
    config.host = host.c_str();
    config.port = std::atoi(port.c_str());
    config.ext_transport = transport;
    config.buffer_size = kMaxFrame;  // so one frame is one WebSocket message
    config.task_core_id_set = true;
    config.task_core_id = kNetworkCore;
    config.reconnect_timeout_ms = 1000;
    config.enable_close_reconnect = true;
    config.network_timeout_ms = 10'000;
    config.ping_interval_sec = 5;
    config.pingpong_timeout_sec = 10;
    client = esp_websocket_client_init(&config);
    ESP_ERROR_CHECK(client ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(
        esp_websocket_register_events(client, WEBSOCKET_EVENT_ANY, on_websocket, nullptr));
}

}  // namespace

void start(ChipSession& chip_session, TaskHandle_t engine) {
    esp_log_level_set("wifi", ESP_LOG_WARN);  // its info lines print the network name
    session = &chip_session;
    engine_task = engine;
    session_lock = xSemaphoreCreateMutex();
    ESP_ERROR_CHECK(session_lock ? ESP_OK : ESP_ERR_NO_MEM);
    const temperature_sensor_config_t range = TEMPERATURE_SENSOR_CONFIG_DEFAULT(-10, 80);
    ESP_ERROR_CHECK(temperature_sensor_install(&range, &thermometer));
    ESP_ERROR_CHECK(temperature_sensor_enable(thermometer));
    ESP_ERROR_CHECK(nvs_flash_init());
    const BaseType_t created =
        xTaskCreatePinnedToCore(sender_task, "sender", 4096, nullptr, 5, &sender, kNetworkCore);
    ESP_ERROR_CHECK(created == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
    create_websocket();  // before Wi-Fi, whose first address starts it
    start_wifi();
}

void wake() { xTaskNotifyGive(sender); }

void report(const Stats& stats) {
    if (reports.free() == 0) return;  // the last ones were not sent yet, the next one is newer
    reports.push(stats);
    wake();
}

}  // namespace network
