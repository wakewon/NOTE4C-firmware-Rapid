/**
 * @file ap_transfer_renderer.h
 * @brief AP Transfer mode renderer for WiFi image upload
 *
 * Display when user enters AP transfer mode from photo gallery:
 * - Shows WiFi AP connection instructions
 * - Displays 192.168.4.1 URL
 * - Shows status during image upload
 */

#ifndef RAWDRAW_AP_TRANSFER_RENDERER_H
#define RAWDRAW_AP_TRANSFER_RENDERER_H

#include "page_renderer.h"
#include "planner_view.h"
#include "rawdraw/style.h"
#include <mutex>
#include <string>

namespace rawdraw {

/**
 * @brief AP Transfer mode renderer
 * 
 * Shows instructions for WiFi AP image upload:
 * 1. "WiFi 已开启"
 * 2. Join InkScreen-AP with the password shown for this session.
 * 3. "浏览器访问 192.168.4.1"
 * 4. Upload progress/status
 */
class ApTransferRenderer : public PageRenderer {
public:
    ApTransferRenderer();
    ~ApTransferRenderer() override;

    // PageRenderer interface
    void Init(int width, int height) override;
    void Render(uint8_t* fb, int width, int height) override;
    bool HandleInput(const ButtonEvent& event) override;

    // Status updates
    enum TransferState {
        kWaitingForConnection,  // AP started, waiting for client
        kConnecting,            // joining the home Wi-Fi before LAN management
        kClientConnected,       // Client connected to AP
        kUploading,             // Image being uploaded
        kProcessing,            // Browser-side image conversion / upload
        kComplete,              // Upload complete, image saved
        kError,                 // Error occurred
    };

    // Thread-safe: called from the HTTP and AP-start tasks.
    void SetState(TransferState state, const std::string& message = "");
    TransferState GetState() const {
        std::lock_guard<std::mutex> lock(state_mutex_);
        return state_;
    }
    void UseDefaultTransferInstructions();
    void SetHotspotPassword(const std::string& password);
    void SetInstructionContent(const std::string& title,
                               const std::string& ssid,
                               const std::string& password,
                               const std::string& url,
                               const std::string& hint,
                               const std::string& exit_hint,
                               bool local_network = false);

    // Exit callback
    void SetExitCallback(std::function<void()> callback);
    void SetIndicators(const DeviceIndicators& indicators) { indicators_ = indicators; }
    PersistentDisplayDependencies GetPersistentDisplayDependencies() const override {
        return PersistentDisplayDependency::Battery | PersistentDisplayDependency::Alerts;
    }

private:
    void RenderInstructions(uint8_t* fb, int width, int height);
    void RenderStatus(uint8_t* fb, int width, int height);
    static std::string FitText(const std::string& text, int max_width);
    DeviceIndicators indicators_;

    // State. state_ and status_message_ are guarded by state_mutex_.
    mutable std::mutex state_mutex_;
    TransferState state_ = kWaitingForConnection;
    std::string status_message_;
    // Photos saved since this transfer session opened; shown on the
    // instructions page, which every upload returns to at once.
    int received_count_ = 0;
    std::string title_text_ = "网页管理";
    std::string ssid_text_ = "InkScreen-AP";
    std::string password_text_;
    std::string url_text_ = "http://192.168.4.1";
    std::string hint_text_;
    bool local_network_ = false;
    std::string exit_hint_text_ = "长按上 退出";
    std::function<void()> exit_callback_;

    // Fonts
    const lv_font_t* font_ = nullptr;
    const lv_font_t* title_font_ = nullptr;

    int width_ = 400;
    int height_ = 300;
};

}  // namespace rawdraw

#endif  // RAWDRAW_AP_TRANSFER_RENDERER_H
