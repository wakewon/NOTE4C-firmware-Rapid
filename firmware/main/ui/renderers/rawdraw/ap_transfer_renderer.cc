/**
 * @file ap_transfer_renderer.cc
 * @brief AP Transfer mode renderer implementation
 */

#include "ap_transfer_renderer.h"
#include "common/outlook_sync.h"
#include "rawdraw/rawdraw.h"
#include "rawdraw/layout_utils.h"
#include "rawdraw/style.h"
#include "rawdraw/theme.h"
#include "rawdraw/planner_font.h"

#include <esp_log.h>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>

extern const lv_font_t SourceHanSansSC_Regular_slim;
extern const lv_font_t SourceHanSansSC_Medium_slim;

namespace rawdraw {

namespace {
static const char* kTag = "ApTransferRenderer";
constexpr const char* kDefaultApIp = "192.168.4.1";

bool LooksLikeIpv4(const std::string& value) {
    int dots = 0;
    int digits = 0;
    for (char ch : value) {
        if (ch >= '0' && ch <= '9') {
            digits++;
        } else if (ch == '.') {
            dots++;
        } else {
            return false;
        }
    }
    return dots == 3 && digits >= 4;
}
}  // namespace

ApTransferRenderer::ApTransferRenderer()
    : font_(&SourceHanSansSC_Regular_slim)
    , title_font_(&SourceHanSansSC_Medium_slim) {
    ESP_LOGI(kTag, "ApTransferRenderer created");
}

ApTransferRenderer::~ApTransferRenderer() {
    ESP_LOGI(kTag, "ApTransferRenderer destroyed");
}

void ApTransferRenderer::Init(int width, int height) {
    width_ = width;
    height_ = height;
    ESP_LOGI(kTag, "ApTransferRenderer initialized: %dx%d", width, height);
}

namespace {
// Drawn like the planner family: black header with the page name and the
// battery, yellow step bands, the address on a red bar (black with yellow
// text in the fast preview).
const lv_font_t* const kPixel = &planner_pixel_16;
constexpr int kHeaderH = 40;

void Fill(uint8_t* fb, int width, int x, int y, int w, int h, Color c) {
    DrawRect(fb, width, {x, y, w, h}, c);
}
void Text(uint8_t* fb, int width, int height, int x, int y, const std::string& s, Color c) {
    DrawText(fb, width, x, y, s.c_str(), kPixel, c, height);
}
int TextWidth(const std::string& s) { return MeasureTextWidth(s.c_str(), kPixel); }

// A browser window: the mark for every web-management screen.
void BrowserMark(uint8_t* fb, int width, int x, int y) {
    Fill(fb, width, x, y, 26, 26, YELLOW);
    DrawRectBorder(fb, width, {x + 3, y + 5, 20, 16}, 2, BLACK);
    Fill(fb, width, x + 3, y + 5, 20, 5, BLACK);
    Fill(fb, width, x + 7, y + 13, 12, 2, BLACK);
    Fill(fb, width, x + 7, y + 17, 8, 2, BLACK);
}

// A numbered yellow band: the step badge is black with a yellow digit.
void StepBand(uint8_t* fb, int width, int height, int y, const char* digit, const std::string& label) {
    Fill(fb, width, 8, y, 384, 30, YELLOW);
    Fill(fb, width, 14, y + 4, 22, 22, BLACK);
    Text(fb, width, height, 21, y + 7, digit, YELLOW);
    Text(fb, width, height, 46, y + 7, label, BLACK);
}

}  // namespace

void ApTransferRenderer::Render(uint8_t* fb, int width, int height) {
    if (!fb) return;
    // SetState() arrives from the HTTP and AP-start tasks while the UI task
    // renders; status_message_ is a heap-backed string once it passes the
    // small-string limit, so an unguarded read could use freed memory.
    std::lock_guard<std::mutex> lock(state_mutex_);
    SetFramebufferHeightHint(height);
    memset(fb, 0x55, (width + 3) / 4 * height);

    Fill(fb, width, 0, 0, width, kHeaderH, BLACK);
    BrowserMark(fb, width, 12, 7);
    Text(fb, width, height, 48, 12, title_text_.empty() ? "网页管理" : title_text_, WHITE);
    DrawHeaderStatus(fb, width, height, 390, 8, indicators_);

    if (state_ == kWaitingForConnection) {
        RenderInstructions(fb, width, height);
    } else {
        RenderStatus(fb, width, height);
    }
}

void ApTransferRenderer::RenderInstructions(uint8_t* fb, int width, int height) {
    // Always show the browser URL. The AP/HTTP startup callback can arrive
    // while the e-paper is busy, so relying on status_message_ made the
    // address occasionally disappear and only show "启动中...".
    const std::string ip = LooksLikeIpv4(status_message_) ? status_message_ : kDefaultApIp;
    const std::string url = url_text_.empty() ? ("http://" + ip) : url_text_;
    ESP_LOGI(kTag, "RenderInstructions ip=%s state=%d message='%s'",
             ip.c_str(), static_cast<int>(state_), status_message_.c_str());
    // The server reports its address once the hotspot and HTTP server are
    // up; until then the page says it is still starting. Every upload ends
    // back here at once, so the count is the on-device receipt for it.
    std::string state_hint;
    if (title_text_ == "网页管理" && !local_network_ && !LooksLikeIpv4(status_message_)) {
        state_hint = "热点启动中";
    } else if (received_count_ > 0) {
        state_hint = "已接收 " + std::to_string(received_count_) + " 张，可继续上传";
    } else if (!hint_text_.empty()) {
        state_hint = hint_text_;
    } else if (!LooksLikeIpv4(status_message_)) {
        state_hint = status_message_.empty() ? "启动中，可先连接热点" : status_message_;
    } else {
        state_hint = "热点已开启，等待连接";
    }
    const std::string ssid = ssid_text_.empty() ? std::string("InkScreen-AP") : ssid_text_;
    const std::string password = password_text_.empty() ? std::string("无") : password_text_;

    if (local_network_) {
        StepBand(fb, width, height, 46, "1", "手机连接同一 Wi-Fi");
        // Give the complete SSID both lines, including 32-byte network names.
        const char* start = ssid.c_str();
        const char* end = start;
        while (*end) {
            const char* next = end;
            utf8_next(&next);
            if (TextWidth(std::string(start, next)) > width - 40) break;
            end = next;
        }
        Text(fb, width, height, 20, 84, std::string(start, end), BLACK);
        if (*end) Text(fb, width, height, 20, 106, end, BLACK);
    } else {
        StepBand(fb, width, height, 46, "1", "手机连接热点");
        Text(fb, width, height, 20, 84, "名称", BLACK);
        Text(fb, width, height, 76, 84, FitText(ssid, 300), BLACK);
        Text(fb, width, height, 20, 106, "密码", BLACK);
        // The password is what people mistype: red ink, black in the preview.
        Text(fb, width, height, 76, 106, password, RED);
    }
    StepBand(fb, width, height, 132, "2", "浏览器打开");
    Fill(fb, width, 8, 168, 384, 34, RED);
    Text(fb, width, height, 20, 177, FitText(url, 360), WHITE);

    if (local_network_) {
        const auto pin = outlook::EditorPin();
        if (!pin.empty()) {
            Text(fb, width, height, 20, 216, "日历编辑码  " + pin, RED);
            Text(fb, width, height, 20, 244, FitText(state_hint, width - 40), BLACK);
            return;
        }
    }
    // Status line: a small black chip and the state in words.
    Fill(fb, width, 12, 222, 10, 10, BLACK);
    Text(fb, width, height, 30, 219, FitText(state_hint, 356), BLACK);
    if (!hint_text_.empty() && hint_text_ != state_hint) {
        Text(fb, width, height, 30, 243, FitText(hint_text_, 356), BLACK);
    }
}

void ApTransferRenderer::RenderStatus(uint8_t* fb, int width, int height) {
    const char* status_text = "";
    const std::string detail = status_message_;
    switch (state_) {
        case kConnecting: status_text = "正在连接 Wi-Fi"; break;
        case kClientConnected: status_text = "设备已连接"; break;
        case kUploading: status_text = "正在上传"; break;
        case kProcessing: status_text = "正在处理图片"; break;
        case kComplete: status_text = "传输完成"; break;
        case kError: status_text = "操作失败"; break;
        default: break;
    }

    // One square mark on the left, the state and detail beside it.
    const int mx = 20, my = 64;
    if (state_ == kComplete) {
        Fill(fb, width, mx, my, 64, 64, YELLOW);
        for (int t = 0; t < 4; ++t) {
            DrawLine(fb, width, {mx + 14, my + 32 + t}, {mx + 26, my + 44 + t}, BLACK);
            DrawLine(fb, width, {mx + 26, my + 44 + t}, {mx + 50, my + 20 + t}, BLACK);
        }
    } else if (state_ == kError) {
        Fill(fb, width, mx, my, 64, 64, RED);
        for (int t = 0; t < 4; ++t) {
            DrawLine(fb, width, {mx + 18 + t, my + 18}, {mx + 44 + t, my + 46}, WHITE);
            DrawLine(fb, width, {mx + 44 + t, my + 18}, {mx + 18 + t, my + 46}, WHITE);
        }
    } else {
        DrawRectBorder(fb, width, {mx, my, 64, 64}, 4, BLACK);
        Fill(fb, width, mx + 22, my + 22, 20, 20, RED);
    }
    Text(fb, width, height, 104, 76, status_text, BLACK);
    if (state_ == kConnecting) {
        Text(fb, width, height, 104, 104, "连上后显示局域网地址", BLACK);
        Text(fb, width, height, 104, 127, "连接失败时自动开启设备热点", BLACK);
    } else if (!detail.empty() && !LooksLikeIpv4(detail)) {
        Text(fb, width, height, 104, 104, FitText(detail, 286), BLACK);
    }
    if (state_ == kUploading || state_ == kProcessing || state_ == kConnecting) {
        // Indeterminate: the work reports no progress, only that it is running.
        const int bar_y = state_ == kConnecting ? 158 : 136;
        DrawRectBorder(fb, width, {104, bar_y, 280, 10}, 1, BLACK);
        Fill(fb, width, 106, bar_y + 2, 90, 6, RED);
    }

    if (state_ != kConnecting) {
        const std::string ip = LooksLikeIpv4(status_message_) ? status_message_ : kDefaultApIp;
        const std::string url = url_text_.empty() ? ("http://" + ip) : url_text_;
        Fill(fb, width, 8, 168, 384, 34, RED);
        Text(fb, width, height, 20, 177, FitText(url, 360), WHITE);
    }
}

std::string ApTransferRenderer::FitText(const std::string& text, int max_width) {
    if (TextWidth(text) <= max_width) return text;
    std::string out;
    const char* p = text.c_str();
    while (*p) {
        const char* start = p;
        utf8_next(&p);
        std::string next = out + std::string(start, p);
        if (TextWidth(next + "…") > max_width) break;
        out = next;
    }
    return out + "…";
}

bool ApTransferRenderer::HandleInput(const ButtonEvent& event) {
    ESP_LOGI(kTag, "HandleInput: type=%d", event.type);

    // AP mode is intentionally stable during slow e-paper refreshes. Only the
    // global 长按上 / BOOT long-press handler exits AP transfer; short clicks do nothing.
    if (event.type == ButtonEvent::kBootClick) {
        ESP_LOGI(kTag, "BOOT click ignored in AP transfer mode");
        return false;
    }

    return false;
}

void ApTransferRenderer::SetState(TransferState state, const std::string& message) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (state == kComplete) {
        ++received_count_;
    }
    state_ = state;
    status_message_ = message;
    ESP_LOGI(kTag, "SetState: %d, message='%s'", state, message.c_str());
}

void ApTransferRenderer::UseDefaultTransferInstructions() {
    SetInstructionContent("网页管理", "InkScreen-AP", "生成中", "http://192.168.4.1/",
                          "无互联网时，选择继续连接");
}

void ApTransferRenderer::SetHotspotPassword(const std::string& password) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    password_text_ = password;
}

void ApTransferRenderer::SetInstructionContent(const std::string& title,
                                               const std::string& ssid,
                                               const std::string& password,
                                               const std::string& url,
                                               const std::string& hint,
                                               bool local_network) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    state_ = kWaitingForConnection;
    received_count_ = 0;
    status_message_.clear();
    local_network_ = local_network;
    title_text_ = title;
    ssid_text_ = ssid;
    password_text_ = password;
    url_text_ = url;
    hint_text_ = hint;
    ESP_LOGI(kTag, "SetInstructionContent title='%s' ssid='%s' url='%s'",
             title_text_.c_str(), ssid_text_.c_str(), url_text_.c_str());
}

void ApTransferRenderer::SetExitCallback(std::function<void()> callback) {
    exit_callback_ = callback;
}

}  // namespace rawdraw
