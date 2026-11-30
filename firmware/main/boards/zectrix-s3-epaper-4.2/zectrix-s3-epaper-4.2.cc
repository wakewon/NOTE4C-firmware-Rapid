#include <driver/gpio.h>
#include <driver/i2c_master.h>
#include <esp_adc/adc_cali.h>
#include <esp_adc/adc_cali_scheme.h>
#include <esp_adc/adc_oneshot.h>
#include <esp_log.h>
#include <esp_sleep.h>
#include <esp_timer.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>

#include "FT/factory_test_service.h"
#include "application.h"
#include "common/voice_memos.h"
#include "board.h"
#include "board_power_bsp.h"
#include "boards/common/gpio_isr_service.h"
#include "boards/common/i2c_bus_lock.h"
#include "boards/common/i2c_power_hook.h"
#include "boards/zectrix/zectrix_nfc.h"
#include "button.h"
#include "charge_status.h"
#include "codecs/es8311_audio_codec.h"
#include "config.h"
#include "custom_lcd_display.h"
#include "display/pages/factory_test_page_adapter.h"
#include "esp_network.h"
#include "network_interface.h"
#include "rtc_pcf8563.h"
#include "ssid_manager.h"
#include "ui/rawdraw_ui_manager.h"
#include "wifi_manager.h"

namespace {

constexpr char kTag[] = "ZectrixFtBoard";
constexpr uint16_t kNavLongPressMs = DESKTOP_BUTTON_LONG_PRESS_MS;
constexpr uint16_t kFactoryComboLongPressMs = 3000;
static std::atomic<bool> s_up_held{false};
static std::atomic<bool> s_down_held{false};
static std::atomic<int64_t> s_up_press_down_ms{-1};
static std::atomic<int64_t> s_down_press_down_ms{-1};
static std::atomic<bool> s_up_long_handled{false};
static std::atomic<bool> s_down_long_handled{false};
static std::atomic<bool> s_wifi_config_combo_handled{false};
constexpr gpio_num_t kBoardUpButtonGpio = TODO_UP_BUTTON_GPIO;
constexpr gpio_num_t kBoardDownButtonGpio = TODO_DOWN_BUTTON_GPIO;
constexpr gpio_num_t kBoardConfirmButtonGpio = BOOT_BUTTON_GPIO;

int64_t NowMs() {
    return esp_timer_get_time() / 1000;
}

// Both releases belong to a chord, even when it ends before the long-press threshold.
static bool s_navigation_chord = false;

void EnterWifiConfigComboOnce() {
    if (s_wifi_config_combo_handled.exchange(true)) {
        return;
    }
    ESP_LOGI(kTag, "UP+DOWN combo detected, entering WiFi config");
    Application::GetInstance().PostButtonAction(
        Application::ButtonAction::WifiConfigCombo);
}

// Button standby: the low-power wait window lets the chip light-sleep, and
// iot_button's 5 ms polling timer would wake it 200 times a second. While the
// window is open that timer is stopped and each key instead gets a level
// interrupt that is also a light-sleep wake source. The first press masks the
// interrupts again and restarts the timer, which then sees the key still down
// and reports the press as usual -- and, running every 5 ms, keeps the chip
// out of light sleep until the application closes the window.
constexpr gpio_num_t kStandbyButtonGpios[] = {
    kBoardUpButtonGpio, kBoardDownButtonGpio, kBoardConfirmButtonGpio};
std::atomic<bool> s_button_standby{false};
bool s_button_standby_isr_ready = false;

// Registered through EnsureGpioIsrService(), which installs the service
// without ESP_INTR_FLAG_IRAM: the handler and what it calls may live in flash.
void ButtonStandbyIsr(void*) {
    for (gpio_num_t gpio : kStandbyButtonGpios) {
        gpio_intr_disable(gpio);
    }
    if (s_button_standby.exchange(false, std::memory_order_acq_rel)) {
        iot_button_resume();
    }
}

class CustomBoard : public Board {
public:
    CustomBoard()
        : up_button_(kBoardUpButtonGpio, false, kNavLongPressMs),
          down_button_(kBoardDownButtonGpio, false, kNavLongPressMs),
          confirm_button_(kBoardConfirmButtonGpio, false, kNavLongPressMs) {
        InitializePower();
        InitializeI2c();
        InitializeRtc();
        InitializeNfc();
        InitializeChargeStatus();
        InitializeBatteryAdc();
        InitializeLcdDisplay();
        InitializeButtons();
        BindFactoryTestCallbacks();
        KeepRailsDrivenInLightSleep();
    }

    std::string GetBoardType() override {
        return "zectrix-s3-epaper-4.2";
    }

    AudioCodec* GetAudioCodec() override {
        ScopedI2cBusLock bus_lock("CustomBoard::GetAudioCodec");
        ESP_ERROR_CHECK(bus_lock.status());
        if (BoardI2cForcePowerOn()) {
            ESP_ERROR_CHECK_WITHOUT_ABORT(i2c_master_bus_reset(i2c_bus_));
        }
        static Es8311AudioCodec codec(i2c_bus_,
                                      I2C_NUM_0,
                                      AUDIO_INPUT_SAMPLE_RATE,
                                      AUDIO_OUTPUT_SAMPLE_RATE,
                                      AUDIO_I2S_GPIO_MCLK,
                                      AUDIO_I2S_GPIO_BCLK,
                                      AUDIO_I2S_GPIO_WS,
                                      AUDIO_I2S_GPIO_DOUT,
                                      AUDIO_I2S_GPIO_DIN,
                                      AUDIO_CODEC_PA_PIN,
                                      AUDIO_CODEC_ES8311_ADDR);
        return &codec;
    }

    Display* GetDisplay() override {
        return display_;
    }

    NetworkInterface* GetNetwork() override {
        return &network_;
    }

    void StartNetwork() override {
        if (network_started_) {
            return;
        }

        WifiManagerConfig config;
        config.ssid_prefix = "ZecTrix";
        config.ap_password = "";  // Open AP — no password needed for easy config
        config.language = "zh-CN";
        if (!WifiManager::GetInstance().Initialize(config)) {
            ESP_LOGE(kTag, "WiFi manager init failed");
            if (network_event_callback_) {
                network_event_callback_(NetworkEvent::Disconnected, "");
            }
            return;
        }

        WifiManager::GetInstance().SetEventCallback([this](WifiEvent event) {
            if (!network_event_callback_) {
                return;
            }

            switch (event) {
                case WifiEvent::Scanning:
                    network_event_callback_(NetworkEvent::Scanning, "");
                    break;
                case WifiEvent::Connecting:
                    network_event_callback_(NetworkEvent::Connecting, WifiManager::GetInstance().GetSsid());
                    break;
                case WifiEvent::Connected:
                    network_event_callback_(NetworkEvent::Connected, WifiManager::GetInstance().GetIpAddress());
                    break;
                case WifiEvent::Disconnected:
                    network_event_callback_(NetworkEvent::Disconnected, "");
                    break;
                case WifiEvent::ConfigModeEnter:
                    network_event_callback_(
                        NetworkEvent::WifiConfigModeEnter,
                        "AP " + WifiManager::GetInstance().GetApSsid() +
                            " PWD " + WifiManager::GetInstance().GetApPassword() +
                            " " + WifiManager::GetInstance().GetApWebUrl());
                    break;
                case WifiEvent::ConfigModeExit:
                    network_event_callback_(NetworkEvent::WifiConfigModeExit, "");
                    break;
            }
        });

        // Initialization is deliberately radio-idle. Station mode is started
        // only for an explicit UI request or a due periodic synchronization;
        // config AP is started only by the UP+DOWN long-press gesture.
        network_started_ = true;
    }

    bool IsFactoryTestMode() const override {
        return false;
    }

    void EnterFactoryTestFlow() override {
        if (voice::MemoBusy()) return;
        if (display_ == nullptr) {
            return;
        }
        display_->ShowFactoryTestPage();
        ESP_LOGI(kTag, "[FULL_COLOR] request source=factory_test");
        display_->RequestUrgentFullRefresh();
        FactoryTestService::Instance().StartFlow();
    }

    const char* GetNetworkStateIcon() override {
        return nullptr;
    }

    bool GetBatteryLevel(int& level, bool& charging, bool& discharging) override {
        ChargeStatus::Snapshot snapshot = charge_status_.Get();
        charging = snapshot.charging;
        discharging = !snapshot.power_present;

        uint16_t voltage_mv = 0;
        uint8_t percent = 0;
        const bool ok = ReadBatteryStatus(voltage_mv, percent);
        level = ok ? static_cast<int>(percent) : -1;
        return ok;
    }

    void SetPowerSaveLevel(PowerSaveLevel level) override {
        switch (level) {
            case PowerSaveLevel::LOW_POWER:
                WifiManager::GetInstance().SetPowerSaveLevel(WifiPowerSaveLevel::LOW_POWER);
                break;
            case PowerSaveLevel::BALANCED:
                WifiManager::GetInstance().SetPowerSaveLevel(WifiPowerSaveLevel::BALANCED);
                break;
            case PowerSaveLevel::PERFORMANCE:
                WifiManager::GetInstance().SetPowerSaveLevel(WifiPowerSaveLevel::PERFORMANCE);
                break;
        }
    }

    std::string GetBoardJson() override {
        return R"({"type":"zectrix-s3-epaper-4.2","mode":"gallery"})";
    }

    std::string GetDeviceStatusJson() override {
        return R"({"mode":"gallery"})";
    }

    void SetNetworkEventCallback(NetworkEventCallback callback) override {
        network_event_callback_ = callback;
    }

    RtcPcf8563* GetRtc() {
        return rtc_.get();
    }

    ZectrixNfc* GetNfc() {
        return nfc_.get();
    }

    ChargeStatus::Snapshot GetChargeSnapshot() const {
        return charge_status_.Get();
    }

    ChargeStatus::Snapshot RefreshChargeSnapshotForFactoryTest() {
        return charge_status_.Get();
    }

    bool IsExternalPowerPresent() {
        return charge_status_.Get().power_present;
    }

    bool ReadBatteryPercentForFactoryTest(int* level) {
        if (level == nullptr) {
            return false;
        }

        uint16_t voltage_mv = 0;
        uint8_t percent = 0;
        const bool ok = ReadBatteryStatus(voltage_mv, percent);
        *level = static_cast<int>(percent);
        return ok;
    }

    void SetFactoryLedOverride(bool enabled, bool blink) {
        if (power_ != nullptr) {
            power_->SetFactoryLedOverride(enabled, blink);
        }
    }

    void FlashActivityLed() override {
        if (power_ != nullptr) {
            power_->FlashActivityLed();
        }
    }

    void PrepareForDeepSleep() {
        // Stop sampling before the LED task goes away: EXT0/EXT1 on the same
        // two charger pins take over as the wake sources during deep sleep.
        charge_status_.StopSampler();
        if (nfc_ != nullptr) {
            nfc_->PowerOff();
        }
        if (power_ != nullptr) {
            power_->PrepareForDeepSleep();
        }
    }

    void PowerOffIdleAudioRail() {
        ScopedI2cBusLock bus_lock("CustomBoard::PowerOffIdleAudioRail");
        if (!bus_lock.locked() || voice::AudioInUse() || (nfc_ && nfc_->IsPowered())) return;
        if (power_ != nullptr) {
            power_->PowerAmpOff();
            power_->PowerAudioOff();
        }
    }

    // Board side of the application's low-power wait window: buttons on
    // interrupts instead of the 5 ms poll, the charger pins and the LED task
    // polled slowly. Refuses, changing nothing, while a key is down or a click
    // is still being decoded. Idempotent, so the application can re-arm it
    // every tick.
    bool EnterLowPowerWait() {
        if (!EnterButtonStandby()) {
            return false;
        }
        charge_status_.SetLowPowerCadence(true);
        if (power_ != nullptr) {
            power_->SetLowPowerCadence(true);
        }
        return true;
    }

    void LeaveLowPowerWait() {
        if (power_ != nullptr) {
            power_->SetLowPowerCadence(false);
        }
        charge_status_.SetLowPowerCadence(false);
        LeaveButtonStandby();
    }

private:
    // See ButtonStandbyIsr(). Refuses while any key is down or a click
    // sequence is still being decoded: stopping the timer then would hold
    // that click back until the window closes.
    bool EnterButtonStandby() {
        if (s_button_standby.load(std::memory_order_acquire)) {
            return true;
        }
        if (!s_button_standby_isr_ready) {
            const esp_err_t err = EnsureGpioIsrService();
            if (err != ESP_OK) {
                ESP_LOGW(kTag, "Button standby unavailable: %s", esp_err_to_name(err));
                return false;
            }
            for (gpio_num_t gpio : kStandbyButtonGpios) {
                gpio_set_intr_type(gpio, GPIO_INTR_DISABLE);
                if (gpio_isr_handler_add(gpio, ButtonStandbyIsr, nullptr) != ESP_OK) {
                    ESP_LOGW(kTag, "Button standby unavailable: GPIO %d", gpio);
                    return false;
                }
                gpio_intr_disable(gpio);
            }
            s_button_standby_isr_ready = true;
        }
        if (!up_button_.IsIdle() || !down_button_.IsIdle() || !confirm_button_.IsIdle()) {
            return false;
        }
        for (gpio_num_t gpio : kStandbyButtonGpios) {
            if (gpio_get_level(gpio) == 0) {
                return false;
            }
        }
        iot_button_stop();
        s_button_standby.store(true, std::memory_order_release);
        // gpio_wakeup_enable() also arms the pin as a low-level interrupt and
        // keeps its pull-up through light sleep. A key pressed in between
        // fires at once and undoes the standby.
        for (gpio_num_t gpio : kStandbyButtonGpios) {
            gpio_wakeup_enable(gpio, GPIO_INTR_LOW_LEVEL);
            gpio_intr_enable(gpio);
        }
        esp_sleep_enable_gpio_wakeup();
        return true;
    }

    void LeaveButtonStandby() {
        if (!s_button_standby_isr_ready) {
            return;
        }
        for (gpio_num_t gpio : kStandbyButtonGpios) {
            gpio_intr_disable(gpio);
        }
        if (s_button_standby.exchange(false, std::memory_order_acq_rel)) {
            iot_button_resume();
        }
        for (gpio_num_t gpio : kStandbyButtonGpios) {
            gpio_wakeup_disable(gpio);
            gpio_set_intr_type(gpio, GPIO_INTR_DISABLE);
        }
        // Light-sleep only. Left armed, it would also keep the RTC peripheral
        // domain powered through deep sleep.
        esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_GPIO);
    }

    // ESP-IDF's light-sleep GPIO workaround isolates every pad during light
    // sleep. The rails below are also pad-held, which keeps them, but the
    // battery latch in particular switches the whole board off if it ever
    // floats: pin all of them to their normal configuration as well, and
    // keep the I2C pull-ups on so the idle bus does not float either.
    void KeepRailsDrivenInLightSleep() {
        constexpr gpio_num_t kPins[] = {
            VBAT_PWR_PIN, EPD_PWR_PIN, Audio_PWR_PIN, Audio_AMP_PIN,
            GPIO_NUM_3 /* power LED */, NFC_PWR_GPIO,
            AUDIO_CODEC_I2C_SDA_PIN, AUDIO_CODEC_I2C_SCL_PIN,
        };
        for (gpio_num_t pin : kPins) {
            gpio_sleep_sel_dis(pin);
        }
    }

    void InitializePower() {
        power_ = std::make_unique<BoardPowerBsp>(EPD_PWR_PIN,
                                                 Audio_PWR_PIN,
                                                 Audio_AMP_PIN,
                                                 VBAT_PWR_PIN,
                                                 &charge_status_);
        power_->VbatPowerOn();
        power_->PowerAudioOn();
        // VBAT_PWR_GPIO is the DOWN key, not a power-good signal. A held
        // wake key must not block board construction. The latch is driven
        // independently by VBAT_PWR_PIN.
        power_->PowerEpdOff();
    }

    void InitializeI2c() {
        ScopedI2cBusLock bus_lock("CustomBoard::InitializeI2c");
        ESP_ERROR_CHECK(bus_lock.status());

        i2c_master_bus_config_t i2c_bus_cfg = {};
        i2c_bus_cfg.i2c_port = static_cast<i2c_port_t>(0);
        i2c_bus_cfg.sda_io_num = AUDIO_CODEC_I2C_SDA_PIN;
        i2c_bus_cfg.scl_io_num = AUDIO_CODEC_I2C_SCL_PIN;
        i2c_bus_cfg.clk_source = I2C_CLK_SRC_DEFAULT;
        i2c_bus_cfg.glitch_ignore_cnt = 7;
        i2c_bus_cfg.intr_priority = 0;
        i2c_bus_cfg.trans_queue_depth = 0;
        i2c_bus_cfg.flags.enable_internal_pullup = 1;
        ESP_ERROR_CHECK(i2c_new_master_bus(&i2c_bus_cfg, &i2c_bus_));
    }

    void InitializeRtc() {
        rtc_ = std::make_unique<RtcPcf8563>(i2c_bus_, RTC_I2C_ADDR);
        if (!rtc_->Init(RTC_INT_GPIO)) {
            ESP_LOGW(kTag, "RTC init failed");
        }
    }

    void InitializeNfc() {
        nfc_ = std::make_unique<ZectrixNfc>(i2c_bus_,
                                            NFC_I2C_ADDR,
                                            NFC_PWR_GPIO,
                                            NFC_FD_GPIO,
                                            NFC_FD_ACTIVE_LEVEL);
        if (!nfc_->Init()) {
            ESP_LOGW(kTag, "NFC init failed");
            nfc_.reset();
        }
    }

    void InitializeChargeStatus() {
        charge_status_.Init(CHARGE_DETECT_GPIO, CHARGE_FULL_GPIO);
        charge_status_.StartSampler();
    }

    void InitializeLcdDisplay() {
        custom_lcd_spi_t lcd_spi_data = {};
        lcd_spi_data.cs = EPD_CS_PIN;
        lcd_spi_data.dc = EPD_DC_PIN;
        lcd_spi_data.rst = EPD_RST_PIN;
        lcd_spi_data.busy = EPD_BUSY_PIN;
        lcd_spi_data.mosi = EPD_MOSI_PIN;
        lcd_spi_data.scl = EPD_SCK_PIN;
        lcd_spi_data.power = EPD_PWR_PIN;
        lcd_spi_data.spi_host = EPD_SPI_NUM;
#if CONFIG_ZECTRIX_EPD_PANEL_4COLOR_SSD2683
        lcd_spi_data.panel_type = EPD_PANEL_4COLOR_SSD2683;
#else
        lcd_spi_data.panel_type = EPD_PANEL_1BPP;
#endif
        // RawDraw now keeps a 2bpp semantic framebuffer even for 1bpp panels.
        // The display driver down-converts RED/YELLOW/BLACK to black and WHITE
        // to white when sending data to a black/white EPD.
        lcd_spi_data.buffer_len = ((EXAMPLE_LCD_WIDTH * 2 + 7) / 8) * EXAMPLE_LCD_HEIGHT;
        display_ = new CustomLcdDisplay(nullptr,
                                        nullptr,
                                        EXAMPLE_LCD_WIDTH,
                                        EXAMPLE_LCD_HEIGHT,
                                        DISPLAY_OFFSET_X,
                                        DISPLAY_OFFSET_Y,
                                        DISPLAY_MIRROR_X,
                                        DISPLAY_MIRROR_Y,
                                        DISPLAY_SWAP_XY,
                                        lcd_spi_data);
    }

    void InitializeButtons() {
        // UP button: navigate to previous page
        up_button_.OnPressDown([]() {
            s_navigation_chord = s_down_held.load();
            if (!s_navigation_chord) {
                s_wifi_config_combo_handled.store(false);
            }
            s_up_held.store(true);
            s_up_press_down_ms.store(NowMs());
            s_up_long_handled.store(false);
        });
        up_button_.OnPressUp([]() {
            const int64_t started_at = s_up_press_down_ms.exchange(-1);
            const bool was_long_press = started_at >= 0 && (NowMs() - started_at) >= kNavLongPressMs;
            if (was_long_press && !s_up_long_handled.exchange(true)) {
                ESP_LOGI(kTag, "UP long press detected on release");
                if (s_down_held.load()) {
                    EnterWifiConfigComboOnce();
                } else if (!s_navigation_chord) {
                    Application::GetInstance().PostButtonAction(
                        Application::ButtonAction::UpLongPress);
                }
            }
            if (started_at >= 0 && !was_long_press && !s_up_long_handled.load() &&
                !s_navigation_chord && !s_wifi_config_combo_handled.load()) {
                Application::GetInstance().PostButtonAction(Application::ButtonAction::UpClick);
            }
            s_up_held.store(false);
        });

        // DOWN button: navigate to next page
        down_button_.OnPressDown([]() {
            s_navigation_chord = s_up_held.load();
            if (!s_navigation_chord) {
                s_wifi_config_combo_handled.store(false);
            }
            s_down_held.store(true);
            s_down_press_down_ms.store(NowMs());
            s_down_long_handled.store(false);
        });
        down_button_.OnPressUp([]() {
            const int64_t started_at = s_down_press_down_ms.exchange(-1);
            const bool was_long_press = started_at >= 0 && (NowMs() - started_at) >= kNavLongPressMs;
            if (was_long_press && !s_down_long_handled.exchange(true)) {
                ESP_LOGI(kTag, "DOWN long press detected on release");
                if (s_up_held.load()) {
                    EnterWifiConfigComboOnce();
                } else if (!s_navigation_chord) {
                    Application::GetInstance().PostButtonAction(
                        Application::ButtonAction::DownLongPress);
                }
            }
            if (started_at >= 0 && !was_long_press && !s_down_long_handled.load() &&
                !s_navigation_chord && !s_wifi_config_combo_handled.load()) {
                Application::GetInstance().PostButtonAction(Application::ButtonAction::DownClick);
            }
            s_down_held.store(false);
        });

        // A chord opens Wi-Fi provisioning; a solitary DOWN hold opens the desktop menu.
        up_button_.OnLongPress([]() {
            s_up_long_handled.store(true);
            if (s_down_held.load()) {
                EnterWifiConfigComboOnce();
            } else if (!s_navigation_chord) {
                Application::GetInstance().PostButtonAction(
                    Application::ButtonAction::UpLongPress);
            }
        });

        down_button_.OnLongPress([]() {
            s_down_long_handled.store(true);
            if (s_up_held.load()) {
                EnterWifiConfigComboOnce();
            } else if (!s_navigation_chord) {
                Application::GetInstance().PostButtonAction(
                    Application::ButtonAction::DownLongPress);
            }
        });

        // CONFIRM (BOOT). Readiness is sampled inside PostButtonAction() at
        // the moment of the event: the release of a BOOT press that woke the
        // device must not act a second time.
        confirm_button_.OnPressDown([this]() {
            if (!boot_sequence_started_) {
                boot_sequence_started_ = true;
                boot_menu_sequence_ = Application::GetInstance().MenuConfirmOnRelease();
            }
            boot_pressed_us_ = esp_timer_get_time();
            // A short release is one command. A click sequence may contain several.
            boot_menu_press_ = boot_menu_sequence_ && Application::GetInstance().MenuConfirmOnRelease();
        });
        confirm_button_.OnPressUp([this]() {
            auto& app = Application::GetInstance();
            last_boot_release_us_ = esp_timer_get_time();
            app.PostButtonAction(Application::ButtonAction::BootReleased);
            if (boot_menu_press_ && last_boot_release_us_ - boot_pressed_us_ < kNavLongPressMs * 1000LL) {
                boot_menu_press_ = false;
                app.PostButtonAction(Application::ButtonAction::MenuConfirm, last_boot_release_us_);
            }
        });
        confirm_button_.OnClick([this]() {
            if (!boot_menu_sequence_)
                Application::GetInstance().PostButtonAction(Application::ButtonAction::BootClick, last_boot_release_us_);
        });
        confirm_button_.OnDoubleClick([this]() {
            if (!boot_menu_sequence_)
                Application::GetInstance().PostButtonAction(Application::ButtonAction::BootDoubleClick, last_boot_release_us_);
        });
        confirm_button_.OnLongPress([this]() {
            boot_menu_press_ = false;
            Application::GetInstance().PostButtonAction(Application::ButtonAction::BootLongPress);
        });
        confirm_button_.OnPressEnd([this]() {
            boot_sequence_started_ = boot_menu_sequence_ = boot_menu_press_ = false;
        });
    }

    void BindFactoryTestCallbacks() {
        auto& factory_test = FactoryTestService::Instance();
        factory_test.SetSnapshotCallback([this](const FactoryTestSnapshot& snapshot) {
            if (display_ == nullptr) {
                return;
            }

            auto* page = display_->GetFactoryTestPageAdapter();
            if (page == nullptr) {
                return;
            }

            DisplayLockGuard lock(display_);
            page->UpdateSnapshot(snapshot);
            display_->RequestUrgentRefresh();
        });

        factory_test.SetShutdownCallback([this]() {
            if (power_ != nullptr) {
                power_->VbatPowerOff();
            }
        });
    }

    void InitializeBatteryAdc() {
        adc_oneshot_unit_init_cfg_t init_config = {
            .unit_id = ADC_UNIT_1,
            .ulp_mode = ADC_ULP_MODE_DISABLE,
        };
        esp_err_t err = adc_oneshot_new_unit(&init_config, &battery_adc_);
        if (err != ESP_OK) {
            ESP_LOGW(kTag, "Battery ADC unavailable: %s", esp_err_to_name(err));
            return;
        }

        adc_oneshot_chan_cfg_t ch_config = {
            .atten = ADC_ATTEN_DB_12,
            .bitwidth = ADC_BITWIDTH_12,
        };
        err = adc_oneshot_config_channel(battery_adc_, ADC_CHANNEL_3, &ch_config);

        adc_cali_curve_fitting_config_t cali_config = {
            .unit_id = ADC_UNIT_1,
            .chan = ADC_CHANNEL_3,
            .atten = ADC_ATTEN_DB_12,
            .bitwidth = ADC_BITWIDTH_12,
        };
        if (err == ESP_OK) {
            err = adc_cali_create_scheme_curve_fitting(&cali_config, &battery_cali_);
        }
        if (err != ESP_OK) {
            ESP_LOGW(kTag, "Battery ADC calibration unavailable: %s", esp_err_to_name(err));
            adc_oneshot_del_unit(battery_adc_);
            battery_adc_ = nullptr;
            return;
        }
    }

    bool ReadBatteryStatus(uint16_t& voltage_mv, uint8_t& percent) {
        if (!battery_adc_) return false;
        std::lock_guard<std::mutex> lock(battery_adc_mutex_);
        int voltage_sum = 0;
        for (int i = 0; i < 10; ++i) {
            int raw = 0;
            int millivolts = 0;
            if (adc_oneshot_read(battery_adc_, ADC_CHANNEL_3, &raw) != ESP_OK ||
                adc_cali_raw_to_voltage(battery_cali_, raw, &millivolts) != ESP_OK) {
                return false;
            }
            voltage_sum += 2 * millivolts;
        }

        const int average_voltage = voltage_sum / 10;
        if (average_voltage <= 0) {
            voltage_mv = 0;
            percent = 0;
            return false;
        }

        int computed_percent =
            (-1 * average_voltage * average_voltage + 9016 * average_voltage - 19189000) / 10000;
        computed_percent = computed_percent > 100 ? 100 : (computed_percent < 0 ? 0 : computed_percent);

        voltage_mv = static_cast<uint16_t>(average_voltage);
        percent = static_cast<uint8_t>(computed_percent);
        return true;
    }

    std::mutex battery_adc_mutex_;
    adc_oneshot_unit_handle_t battery_adc_ = nullptr;
    adc_cali_handle_t battery_cali_ = nullptr;
    EspNetwork network_;
    NetworkEventCallback network_event_callback_;
    bool network_started_ = false;
    CustomLcdDisplay* display_ = nullptr;
    std::unique_ptr<BoardPowerBsp> power_;
    i2c_master_bus_handle_t i2c_bus_ = nullptr;
    std::unique_ptr<RtcPcf8563> rtc_;
    std::unique_ptr<ZectrixNfc> nfc_;
    ChargeStatus charge_status_;
    Button up_button_;
    Button down_button_;
    Button confirm_button_;
    int64_t boot_pressed_us_ = 0;
    bool boot_sequence_started_ = false, boot_menu_sequence_ = false, boot_menu_press_ = false;
    int64_t last_boot_release_us_ = 0;
};

}  // namespace

DECLARE_BOARD(CustomBoard);

extern "C" void BoardOnNetworkConnected() {
}

extern "C" void BoardOnNetworkDisconnected() {
}

extern "C" RtcPcf8563* ZectrixGetRtc() {
    auto& board = static_cast<CustomBoard&>(Board::GetInstance());
    return board.GetRtc();
}

extern "C" ChargeStatus::Snapshot ZectrixGetChargeSnapshot() {
    auto& board = static_cast<CustomBoard&>(Board::GetInstance());
    return board.GetChargeSnapshot();
}

extern "C" ChargeStatus::Snapshot ZectrixRefreshChargeSnapshotForFactoryTest() {
    auto& board = static_cast<CustomBoard&>(Board::GetInstance());
    return board.RefreshChargeSnapshotForFactoryTest();
}

extern "C" bool ZectrixIsExternalPowerPresent() {
    auto& board = static_cast<CustomBoard&>(Board::GetInstance());
    return board.IsExternalPowerPresent();
}

extern "C" bool ZectrixReadBatteryPercentForFactoryTest(int* level) {
    auto& board = static_cast<CustomBoard&>(Board::GetInstance());
    return board.ReadBatteryPercentForFactoryTest(level);
}

extern "C" void ZectrixSetFactoryLedOverride(bool enabled, bool blink) {
    auto& board = static_cast<CustomBoard&>(Board::GetInstance());
    board.SetFactoryLedOverride(enabled, blink);
}

extern "C" ZectrixNfc* ZectrixGetNfc() {
    auto& board = static_cast<CustomBoard&>(Board::GetInstance());
    return board.GetNfc();
}

extern "C" void ZectrixPrepareForDeepSleep() {
    auto& board = static_cast<CustomBoard&>(Board::GetInstance());
    board.PrepareForDeepSleep();
}

extern "C" void ZectrixPowerOffIdleAudioRail() {
    auto& board = static_cast<CustomBoard&>(Board::GetInstance());
    board.PowerOffIdleAudioRail();
}

extern "C" bool ZectrixEnterLowPowerWait() {
    auto& board = static_cast<CustomBoard&>(Board::GetInstance());
    return board.EnterLowPowerWait();
}

extern "C" void ZectrixLeaveLowPowerWait() {
    auto& board = static_cast<CustomBoard&>(Board::GetInstance());
    board.LeaveLowPowerWait();
}
