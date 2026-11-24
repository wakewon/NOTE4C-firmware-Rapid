#include "rtc_pcf8563.h"

#include <chrono>
#include <driver/gpio.h>
#include <esp_log.h>

namespace {
constexpr uint8_t kRegCtrl1 = 0x00;
constexpr uint8_t kRegCtrl2 = 0x01;
constexpr uint8_t kRegSeconds = 0x02;
constexpr uint8_t kRegMinutes = 0x03;
constexpr uint8_t kRegHours = 0x04;
constexpr uint8_t kRegDays = 0x05;
constexpr uint8_t kRegWeekdays = 0x06;
constexpr uint8_t kRegMonths = 0x07;
constexpr uint8_t kRegYears = 0x08;
constexpr uint8_t kRegAlarmMinute = 0x09;
constexpr uint8_t kRegAlarmHour = 0x0A;
constexpr uint8_t kRegAlarmDay = 0x0B;
constexpr uint8_t kRegAlarmWeekday = 0x0C;
constexpr uint8_t kRegTimerControl = 0x0E;
constexpr uint8_t kRegTimerValue = 0x0F;

constexpr uint8_t kCtrl2AlarmFlag      = 1 << 3; // AF
constexpr uint8_t kCtrl2TimerFlag      = 1 << 2; // TF
constexpr uint8_t kCtrl2AlarmIntEnable = 1 << 1; // AIE
constexpr uint8_t kCtrl2TimerIntEnable = 1 << 0; // TIE
constexpr uint8_t kAlarmDisableBit = 1 << 7;
constexpr uint8_t kTimerEnable = 1 << 7;
constexpr uint8_t kTimerFreq1Hz = 0x02;

static constexpr uint8_t kCtrl2WritableMask = 0x1F; // bits[4:0]

constexpr char kTag[] = "RtcPcf8563";
}  // namespace

RtcPcf8563::RtcPcf8563(i2c_master_bus_handle_t i2c_bus, uint8_t addr)
    : I2cDevice(i2c_bus, addr) {}

bool RtcPcf8563::Init(gpio_num_t int_gpio) {
    int_gpio_ = int_gpio;

    if (int_gpio_ != GPIO_NUM_NC) {
        gpio_config_t cfg = {};
        cfg.pin_bit_mask = 1ULL << int_gpio_;
        cfg.mode = GPIO_MODE_INPUT;
        cfg.pull_up_en = GPIO_PULLUP_ENABLE;
        cfg.pull_down_en = GPIO_PULLDOWN_DISABLE;
        cfg.intr_type = GPIO_INTR_DISABLE;
        if (gpio_config(&cfg) != ESP_OK) {
            ESP_LOGE(kTag, "Failed to config RTC INT GPIO");
            return false;
        }
    }

    return ClearAlarmFlag();
}

bool RtcPcf8563::SetTime(const tm& local_tm) {
    // PCF8563 auto-increments its register pointer. Write the complete time in
    // one transaction so a transient bus failure cannot leave a mixture of old
    // and new date fields, and so the newly powered shared I2C rail is not
    // stressed by seven back-to-back START/STOP sequences.
    const uint8_t values[] = {
        static_cast<uint8_t>(ToBcd(local_tm.tm_sec) & 0x7F),
        static_cast<uint8_t>(ToBcd(local_tm.tm_min) & 0x7F),
        static_cast<uint8_t>(ToBcd(local_tm.tm_hour) & 0x3F),
        static_cast<uint8_t>(ToBcd(local_tm.tm_mday) & 0x3F),
        static_cast<uint8_t>(ToBcd(local_tm.tm_wday) & 0x07),
        static_cast<uint8_t>(ToBcd(local_tm.tm_mon + 1) & 0x1F),
        ToBcd(local_tm.tm_year % 100),
    };
    return WriteRegs(kRegSeconds, values, sizeof(values)) == ESP_OK;
}

bool RtcPcf8563::GetTime(tm& out_local_tm) {
    uint8_t buf[7] = {};
    if (ReadRegs(kRegSeconds, buf, sizeof(buf)) != ESP_OK) {
        return false;
    }

    // VL means that the oscillator or calendar lost integrity. mktime()
    // also silently normalizes out-of-range fields into a plausible date.
    if (buf[0] & 0x80) return false;
    constexpr uint8_t masks[] = {0x7f, 0x7f, 0x3f, 0x3f, 0x07, 0x1f, 0xff};
    for (size_t i = 0; i < sizeof(buf); ++i) {
        buf[i] &= masks[i];
        if ((buf[i] & 0x0f) > 9 || (buf[i] >> 4) > 9) return false;
    }
    tm local = {};
    local.tm_sec = FromBcd(buf[0]);
    local.tm_min = FromBcd(buf[1]);
    local.tm_hour = FromBcd(buf[2]);
    local.tm_mday = FromBcd(buf[3]);
    local.tm_wday = buf[4];
    local.tm_mon = FromBcd(buf[5]) - 1;
    local.tm_year = FromBcd(buf[6]) + 100;
    const auto date = std::chrono::year{local.tm_year + 1900} /
        unsigned(local.tm_mon + 1) / unsigned(local.tm_mday);
    if (!date.ok() || local.tm_sec > 59 || local.tm_min > 59 ||
        local.tm_hour > 23 || local.tm_wday > 6) return false;
    out_local_tm = local;
    return true;
}

bool RtcPcf8563::ReadOscillatorSecond(int& second) {
    // The seconds counter can be tested even when VL says the calendar has
    // never been set. Reading it preserves VL and every calendar register.
    uint8_t value = 0;
    if (ReadReg(kRegSeconds, &value) != ESP_OK) return false;
    value &= 0x7f;
    if (value > 0x59 || (value & 0x0f) > 9) return false;
    second = FromBcd(value);
    return true;
}

bool RtcPcf8563::SetAlarm(const tm& target_local_tm) {
    const uint8_t values[] = {
        static_cast<uint8_t>(ToBcd(target_local_tm.tm_min) & 0x7F),
        static_cast<uint8_t>(ToBcd(target_local_tm.tm_hour) & 0x3F),
        static_cast<uint8_t>(ToBcd(target_local_tm.tm_mday) & 0x3F),
        kAlarmDisableBit,
    };
    return WriteRegs(kRegAlarmMinute, values, sizeof(values)) == ESP_OK &&
           ClearAlarmFlag() && EnableInterrupt(true);
}

bool RtcPcf8563::DisableAlarm() {
    const uint8_t values[] = {
        kAlarmDisableBit, kAlarmDisableBit, kAlarmDisableBit, kAlarmDisableBit,
    };
    return WriteRegs(kRegAlarmMinute, values, sizeof(values)) == ESP_OK &&
           EnableInterrupt(false);
}

bool RtcPcf8563::ClearAlarmFlag() {
    uint8_t ctrl2 = 0;
    if (ReadReg(kRegCtrl2, &ctrl2) != ESP_OK) {
        return false;
    }
    ctrl2 &= kCtrl2WritableMask;
    ctrl2 &= ~kCtrl2AlarmFlag; // clear AF(bit3)
    return WriteReg(kRegCtrl2, ctrl2) == ESP_OK;
}

bool RtcPcf8563::EnableInterrupt(bool enable) {
    uint8_t ctrl2 = 0;
    if (ReadReg(kRegCtrl2, &ctrl2) != ESP_OK) {
        return false;
    }
    ctrl2 &= kCtrl2WritableMask;
    if (enable) {
        ctrl2 |= kCtrl2AlarmIntEnable;
    } else {
        ctrl2 &= ~kCtrl2AlarmIntEnable;
    }
    return WriteReg(kRegCtrl2, ctrl2) == ESP_OK;
}

bool RtcPcf8563::IsAlarmFired() {
    uint8_t ctrl2 = 0;
    if (ReadReg(kRegCtrl2, &ctrl2) != ESP_OK) {
        return false;
    }
    return (ctrl2 & kCtrl2AlarmFlag) != 0;
}

bool RtcPcf8563::StartCountdownTimer(uint8_t seconds) {
    const uint8_t timer_value = seconds == 0 ? 1 : seconds;
    if (!StopCountdownTimer() || !ClearTimerFlag()) {
        return false;
    }
    if (WriteReg(kRegTimerValue, timer_value) != ESP_OK ||
        WriteReg(kRegTimerControl,
                 static_cast<uint8_t>(kTimerEnable | kTimerFreq1Hz)) != ESP_OK) {
        return false;
    }

    uint8_t ctrl2 = 0;
    if (ReadReg(kRegCtrl2, &ctrl2) != ESP_OK) {
        return false;
    }
    ctrl2 &= kCtrl2WritableMask;
    ctrl2 |= kCtrl2TimerIntEnable;
    return WriteReg(kRegCtrl2, ctrl2) == ESP_OK;
}

bool RtcPcf8563::StopCountdownTimer() {
    if (WriteReg(kRegTimerControl, 0x00) != ESP_OK) {
        return false;
    }
    uint8_t ctrl2 = 0;
    if (ReadReg(kRegCtrl2, &ctrl2) != ESP_OK) {
        return false;
    }
    ctrl2 &= kCtrl2WritableMask;
    ctrl2 &= ~kCtrl2TimerIntEnable;
    return WriteReg(kRegCtrl2, ctrl2) == ESP_OK;
}

bool RtcPcf8563::ClearTimerFlag() {
    uint8_t ctrl2 = 0;
    if (ReadReg(kRegCtrl2, &ctrl2) != ESP_OK) {
        return false;
    }
    ctrl2 &= kCtrl2WritableMask;
    ctrl2 &= ~kCtrl2TimerFlag;
    return WriteReg(kRegCtrl2, ctrl2) == ESP_OK;
}

bool RtcPcf8563::IsTimerFired() {
    uint8_t ctrl2 = 0;
    if (ReadReg(kRegCtrl2, &ctrl2) != ESP_OK) {
        return false;
    }
    return (ctrl2 & kCtrl2TimerFlag) != 0;
}

bool RtcPcf8563::ResetI2cBus(const char* reason) {
    esp_err_t ret = ResetBus(reason);
    ESP_LOGW(kTag, "ResetI2cBus reason=%s ret=%s",
             reason ? reason : "unknown",
             esp_err_to_name(ret));
    return ret == ESP_OK;
}

void RtcPcf8563::OnInterrupt(std::function<void()> callback) {
    callback_ = std::move(callback);
}

void RtcPcf8563::NotifyFromIsr() {
    interrupt_pending_.store(true, std::memory_order_release);
    if (callback_) {
        callback_();
    }
}

bool RtcPcf8563::ConsumeInterrupt() {
    return interrupt_pending_.exchange(false, std::memory_order_acq_rel);
}

uint8_t RtcPcf8563::ToBcd(int value) {
    return static_cast<uint8_t>(((value / 10) << 4) | (value % 10));
}

int RtcPcf8563::FromBcd(uint8_t value) {
    return ((value >> 4) * 10) + (value & 0x0F);
}
