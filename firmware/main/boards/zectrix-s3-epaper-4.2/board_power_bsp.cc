#include <stdio.h>
#include <driver/gpio.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include "board_power_bsp.h"
#include "charge_status.h"
#include "config.h"

void BoardPowerBsp::PowerLedTask(void *arg) {
    auto* self = static_cast<BoardPowerBsp*>(arg);
    gpio_config_t gpio_conf = {};
    gpio_conf.intr_type     = GPIO_INTR_DISABLE;
    gpio_conf.mode          = GPIO_MODE_OUTPUT;
    gpio_conf.pin_bit_mask  = (0x1ULL << GPIO_NUM_3);
    gpio_conf.pull_down_en  = GPIO_PULLDOWN_DISABLE;
    gpio_conf.pull_up_en    = GPIO_PULLUP_ENABLE;
    ESP_ERROR_CHECK_WITHOUT_ABORT(gpio_config(&gpio_conf));
    bool lit = false;
    auto set_led = [&](bool on) {
        gpio_hold_dis(GPIO_NUM_3);
        gpio_set_level(GPIO_NUM_3, on ? 0 : 1);
        gpio_hold_en(GPIO_NUM_3);
        lit = on;
    };
    auto wait_pulse = [](int ms) {
        return ulTaskNotifyTake(pdFALSE, pdMS_TO_TICKS(ms)) > 0;
    };
    bool pulse = false;
    for (;;) {
        if (self->led_override_enabled_.load(std::memory_order_relaxed)) {
            const bool blink = self->led_override_blink_.load(std::memory_order_relaxed);
            set_led(blink && !lit);
            pulse = wait_pulse(500);
            continue;
        }
        if (pulse) {
            // 充满时指示灯常亮，用一次短暂熄灭表示录音边界。
            const bool previous = lit;
            set_led(!previous);
            vTaskDelay(pdMS_TO_TICKS(120));
            set_led(previous);
            vTaskDelay(pdMS_TO_TICKS(80));
            pulse = wait_pulse(0);
            continue;
        }
        const auto status = self->charge_status_ ? self->charge_status_->Get() : ChargeStatus::Snapshot{};
        if (status.full) {
            set_led(true);
            pulse = wait_pulse(500);
        } else if (status.charging) {
            set_led(true);
            pulse = wait_pulse(200);
            if (!pulse) {
                set_led(false);
                pulse = wait_pulse(2800);
            }
        } else {
            set_led(false);
            pulse = wait_pulse(self->low_power_cadence_.load(std::memory_order_relaxed) ? 2000 : 500);
        }
    }
}

BoardPowerBsp::BoardPowerBsp(int epdPowerPin, int audioPowerPin, int audioAmpPin, int vbatPowerPin,
                             ChargeStatus* charge_status)
    : epdPowerPin_(epdPowerPin),
      audioPowerPin_(audioPowerPin),
      audioAmpPin_(audioAmpPin),
      vbatPowerPin_(vbatPowerPin),
      charge_status_(charge_status) {
    gpio_config_t gpio_conf = {};
    gpio_conf.intr_type     = GPIO_INTR_DISABLE;
    gpio_conf.mode          = GPIO_MODE_OUTPUT;
    gpio_conf.pin_bit_mask  = (0x1ULL << epdPowerPin_) | (0x1ULL << audioPowerPin_) | (0x1ULL << audioAmpPin_);
    gpio_conf.pull_down_en  = GPIO_PULLDOWN_DISABLE;
    // The panel, audio and amplifier rails are off, pad-held low, for most of
    // the device's life and all of deep sleep, where an internal pull-up on
    // each drew ~70 uA (3.3 V over ~45 kOhm) against the low level.
    gpio_conf.pull_up_en    = GPIO_PULLUP_DISABLE;
    ESP_ERROR_CHECK_WITHOUT_ABORT(gpio_config(&gpio_conf));
    // The battery latch is held high, so its pull-up costs nothing and still
    // keeps it from floating: the whole board switches off if it ever does.
    gpio_conf.pin_bit_mask  = 0x1ULL << vbatPowerPin_;
    gpio_conf.pull_up_en    = GPIO_PULLUP_ENABLE;
    ESP_ERROR_CHECK_WITHOUT_ABORT(gpio_config(&gpio_conf));
    // BoardI2cForcePowerOn() must be able to observe the actual state of the
    // shared audio/I2C-pull-up rail. ESP-IDF's gpio_get_level() always returns
    // zero for output-only pads, so keep input sensing enabled on this pin.
    ESP_ERROR_CHECK_WITHOUT_ABORT(gpio_set_direction(
        static_cast<gpio_num_t>(audioPowerPin_), GPIO_MODE_INPUT_OUTPUT));
    xTaskCreatePinnedToCore(PowerLedTask, "PowerLedTask", 3 * 1024, this, 2, &led_task_, 0);
}

BoardPowerBsp::~BoardPowerBsp() {
}

void BoardPowerBsp::PowerEpdOn() {
    gpio_hold_dis((gpio_num_t) epdPowerPin_);
    gpio_set_level((gpio_num_t) epdPowerPin_, 1);
    gpio_hold_en((gpio_num_t)epdPowerPin_);
}

void BoardPowerBsp::PowerEpdOff() {
    gpio_hold_dis((gpio_num_t) epdPowerPin_);
    gpio_set_level((gpio_num_t) epdPowerPin_, 0);
    gpio_hold_en((gpio_num_t)epdPowerPin_);
}

void BoardPowerBsp::PowerAmpOn() {
    gpio_hold_dis((gpio_num_t)audioAmpPin_);
    gpio_set_level((gpio_num_t) audioAmpPin_, 1);
    gpio_hold_en((gpio_num_t)audioAmpPin_);
}

void BoardPowerBsp::PowerAmpOff() {
    gpio_hold_dis((gpio_num_t)audioAmpPin_);
    gpio_set_level((gpio_num_t) audioAmpPin_, 0);
    gpio_hold_en((gpio_num_t)audioAmpPin_);
}

void BoardPowerBsp::PowerAudioOn() {
    gpio_hold_dis((gpio_num_t)audioPowerPin_);
    gpio_set_level((gpio_num_t) audioPowerPin_, 1);
    gpio_hold_en((gpio_num_t)audioPowerPin_);
}

void BoardPowerBsp::PowerAudioOff() {
    gpio_hold_dis((gpio_num_t)audioPowerPin_);
    gpio_set_level((gpio_num_t) audioPowerPin_, 0);
    gpio_hold_en((gpio_num_t)audioPowerPin_);
}

void BoardPowerBsp::VbatPowerOn() {
    gpio_hold_dis((gpio_num_t)vbatPowerPin_);
    gpio_set_level((gpio_num_t) vbatPowerPin_, 1);
    gpio_hold_en((gpio_num_t)vbatPowerPin_);
}

void BoardPowerBsp::VbatPowerOff() {
    gpio_hold_dis((gpio_num_t)vbatPowerPin_);
    gpio_set_level((gpio_num_t) vbatPowerPin_, 0);
    gpio_hold_en((gpio_num_t)vbatPowerPin_);
}

void BoardPowerBsp::SetFactoryLedOverride(bool enabled, bool blink) {
    led_override_enabled_.store(enabled, std::memory_order_relaxed);
    led_override_blink_.store(blink, std::memory_order_relaxed);
}

void BoardPowerBsp::FlashActivityLed() {
    if (led_task_) xTaskNotifyGive(led_task_);
}

void BoardPowerBsp::PrepareForDeepSleep() {
    if (led_task_ != nullptr) {
        TaskHandle_t task = led_task_;
        led_task_ = nullptr;
        vTaskDelete(task);
    }
    gpio_hold_dis(GPIO_NUM_3);
    gpio_set_level(GPIO_NUM_3, 1);
    gpio_hold_en(GPIO_NUM_3);
    PowerAmpOff();
    PowerAudioOff();
    // Keep the SSD2683 reset asserted while its supply is held off. This avoids
    // back-power/leakage through a high reset input and guarantees a known
    // controller state on the next timer wake.
    gpio_hold_dis(static_cast<gpio_num_t>(EPD_RST_PIN));
    gpio_set_direction(static_cast<gpio_num_t>(EPD_RST_PIN), GPIO_MODE_OUTPUT);
    gpio_set_level(static_cast<gpio_num_t>(EPD_RST_PIN), 0);
    gpio_hold_en(static_cast<gpio_num_t>(EPD_RST_PIN));
    PowerEpdOff();
}
