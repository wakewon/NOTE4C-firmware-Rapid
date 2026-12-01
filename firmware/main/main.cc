#include <esp_log.h>
#include <esp_err.h>
#include <nvs.h>
#include <nvs_flash.h>
#include <driver/gpio.h>
#include <esp_event.h>
#include <esp_sleep.h>
#include <esp_system.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "application.h"
#include "common/display_stall_guard.h"
#include "system_info.h"

#define TAG "main"

// Survives the deep-sleep bounce below. RTC_DATA is reloaded from flash on
// every other reset (esp_restart() included), which is what re-arms it.
// Used to avoid bouncing more than once per software reset, and to recognise
// the boot that follows the bounce.
static RTC_DATA_ATTR bool s_sw_reset_bounced = false;

static void LogNvsStats() {
    nvs_stats_t stats = {};
    esp_err_t ret = nvs_get_stats(nullptr, &stats);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "NVS stats read failed: %s", esp_err_to_name(ret));
        return;
    }
    uint32_t used = stats.used_entries;
    uint32_t total = stats.total_entries;
    uint32_t free_entries = stats.free_entries;
    uint32_t percent = (total > 0) ? (used * 100U / total) : 0;
    ESP_LOGI(TAG, "NVS stats: used=%u free=%u total=%u (%u%%) namespaces=%u",
             used, free_entries, total, percent, stats.namespace_count);
}

extern "C" void app_main(void)
{
    // Release the global deep-sleep hold before the board BSP reconfigures its
    // retained output rails for this wake cycle.
    gpio_deep_sleep_hold_dis();

    // Display-stall recovery deliberately uses esp_restart(). Consume its RTC
    // marker before the generic software-reset workaround below so this boot is
    // treated as an interactive recovery, not bounced through a timer wake and
    // mistaken for another scheduled slideshow cycle.
    const bool display_stall_recovery_boot = ConsumeDisplayStallRecoveryBoot();

    // Some soft/external reset paths leave the Wi-Fi RF state dirty until the
    // next hardware-equivalent reset. For those reset reasons only, perform a
    // brief deep-sleep round-trip once to come back with clean radio state.
    //
    // The boot that follows the bounce reports a deep-sleep timer wake. Now
    // that the application's retained schedule survives esp_restart(), that
    // boot would pass for a scheduled one, so it is identified here and
    // handed over explicitly.
    bool user_restart_bounce = false;
    {
        const auto reason = esp_reset_reason();
        user_restart_bounce = s_sw_reset_bounced && reason == ESP_RST_DEEPSLEEP;
        ESP_LOGI(TAG, "Boot reset reason=%d bounced=%d display_stall_recovery=%d",
                 reason, s_sw_reset_bounced ? 1 : 0,
                 display_stall_recovery_boot ? 1 : 0);
        // Keep this narrowly scoped. External reset after flashing should boot
        // like a normal hardware reset; bouncing that path through deep sleep
        // has proven flaky on this board. Only software-reset paths still get
        // the one-shot deep-sleep bounce. A display-stall recovery skips the
        // bounce so the device returns to an input-ready interactive boot.
        const bool need_bounce = !display_stall_recovery_boot &&
                                 !s_sw_reset_bounced &&
                                 (reason == ESP_RST_SW);
        if (need_bounce) {
            ESP_LOGI(TAG, "Reset reason %d — bouncing via deep sleep for clean Wi-Fi init", reason);
            s_sw_reset_bounced = true;
            esp_sleep_enable_timer_wakeup(500000ULL);  // 500 ms
            esp_deep_sleep_start();
        }
        s_sw_reset_bounced = false;
    }  // clear for next time

    // Initialize NVS flash for WiFi configuration
    esp_err_t ret = nvs_flash_init();
    if (ret != ESP_OK) {
        // This partition also holds provider credentials and device identity.
        // A failed mount, including a downgrade, must not erase it or cause
        // continuous software-reset / timer-wake cycles on battery.
        ESP_LOGE(TAG, "NVS unavailable (%s); configuration retained, retrying in one hour",
                 esp_err_to_name(ret));
        esp_sleep_enable_timer_wakeup(3600ULL * 1000000);
        esp_deep_sleep_start();
    }
    LogNvsStats();

    auto& app = Application::GetInstance();
    // Arm liveness protection before constructing board peripherals.  The
    // guard uses only atomically published state, so it can also recover an
    // initialization deadlock instead of starting too late to observe it.
    RuntimeGuardNoteProgress(RuntimeGuardPhase::Initializing);
    StartDisplayStallGuard();
    app.Initialize(display_stall_recovery_boot, user_restart_bounce);
    app.Run();  // This function runs the main event loop and never returns
}
