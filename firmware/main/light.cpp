#include "light.hpp"

#include <atomic>
#include <cstdint>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "led_strip.h"
#include "sdkconfig.h"

namespace light {
namespace {

constexpr int kNetworkCore = 0;
constexpr std::uint8_t kNothing = 0xFF;
constexpr std::uint32_t kBrightness = 12;  // of 255, it is a very bright light
constexpr TickType_t kFlash = pdMS_TO_TICKS(60);

// The latest trade wins. Nobody can see single flashes faster than this anyway.
std::atomic<std::uint8_t> next{kNothing};

void light_task(void*) {
    led_strip_config_t strip{};
    strip.strip_gpio_num = CONFIG_EXCHANGE_LIGHT_GPIO;
    strip.max_leds = 1;
    strip.led_model = LED_MODEL_WS2812;
    led_strip_rmt_config_t rmt{};
    rmt.resolution_hz = 10'000'000;
    led_strip_handle_t led = nullptr;
    ESP_ERROR_CHECK(led_strip_new_rmt_device(&strip, &rmt, &led));
    ESP_ERROR_CHECK(led_strip_clear(led));
    for (;;) {
        const std::uint8_t side = next.exchange(kNothing, std::memory_order_relaxed);
        if (side != kNothing) {
            const bool buy = side == static_cast<std::uint8_t>(exchange::Side::Buy);
            led_strip_set_pixel(led, 0, buy ? 0 : kBrightness, buy ? kBrightness : 0, 0);
            led_strip_refresh(led);
            vTaskDelay(kFlash);
            led_strip_clear(led);
        }
        vTaskDelay(kFlash);
    }
}

}  // namespace

void start() {
    if (CONFIG_EXCHANGE_LIGHT_GPIO < 0) return;
    xTaskCreatePinnedToCore(light_task, "light", 3072, nullptr, 1, nullptr, kNetworkCore);
}

void show(exchange::Side side) {
    next.store(static_cast<std::uint8_t>(side), std::memory_order_relaxed);
}

}  // namespace light
