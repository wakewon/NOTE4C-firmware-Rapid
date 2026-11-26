/**
 * @file photo_gallery.cc
 * @brief Memory-style gallery renderer for rawdraw mode
 */

#include "photo_gallery.h"
#include "common/photo_storage.h"
#include "rawdraw/components/footer_bar.h"
#include "rawdraw/layout_utils.h"
#include "rawdraw/rawdraw.h"
#include "rawdraw/style.h"
#include "rawdraw/theme.h"
#include "rawdraw/planner_font.h"

#include <esp_log.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

extern const lv_font_t SourceHanSansSC_Regular_slim;
extern const lv_font_t SourceHanSansSC_Medium_slim;
extern const lv_font_t font_zectrix_16_1;
extern const lv_font_t fa_settings_16;

namespace rawdraw {

namespace {

static const char* kTag = "PhotoGallery";

std::string FitTextToWidth(const std::string& text, const lv_font_t* font, int max_width) {
    if (!font || max_width <= 0 || text.empty()) return "";
    if (MeasureTextWidth(text.c_str(), font) <= max_width) return text;

    static const std::string kEllipsis = "...";
    const int ellipsis_w = MeasureTextWidth(kEllipsis.c_str(), font);
    if (ellipsis_w >= max_width) return "";

    std::string fitted;
    const char* p = text.c_str();
    while (*p) {
        const char* start = p;
        uint32_t ch = utf8_next(&p);
        if (ch == 0) break;

        std::string next = fitted;
        next.append(start, p - start);
        next += kEllipsis;
        if (MeasureTextWidth(next.c_str(), font) > max_width) break;
        fitted.append(start, p - start);
    }
    fitted += kEllipsis;
    return fitted;
}

std::vector<std::string> WrapText(const std::string& text, const lv_font_t* font,
                                  int max_width, size_t max_lines) {
    std::vector<std::string> lines;
    if (!font || max_width <= 0 || text.empty()) return lines;

    std::string current;
    const char* p = text.c_str();
    while (*p) {
        const char* start = p;
        uint32_t ch = utf8_next(&p);
        if (ch == 0) break;

        if (ch == '\n') {
            if (!current.empty()) lines.push_back(current);
            current.clear();
            if (lines.size() >= max_lines) break;
            continue;
        }

        std::string next = current;
        next.append(start, p - start);
        if (!current.empty() && MeasureTextWidth(next.c_str(), font) > max_width) {
            lines.push_back(current);
            current.assign(start, p - start);
            if (lines.size() >= max_lines) break;
        } else {
            current = std::move(next);
        }
    }

    if (lines.size() < max_lines && !current.empty()) {
        lines.push_back(current);
    }
    if (lines.size() > max_lines) {
        lines.resize(max_lines);
    }
    if (lines.size() == max_lines && p && *p) {
        lines.back() = FitTextToWidth(lines.back() + "...", font, max_width);
    }
    return lines;
}

int BytesPerRow1bpp(int width) {
    return std::max(1, (width + 7) / 8);
}

int BytesPerRow2bpp(int width) {
    return std::max(1, (width + 3) / 4);
}

bool IsBwry2bppImage(int width, int height, uint32_t size) {
    return width > 0 && height > 0 && size >= static_cast<uint32_t>(BytesPerRow2bpp(width) * height);
}

bool IsMono1bppImage(int width, int height, uint32_t size) {
    return width > 0 && height > 0 && size >= static_cast<uint32_t>(BytesPerRow1bpp(width) * height);
}

Color ReadPhotoPixelColor(const uint8_t* data, uint32_t size, int photo_width, bool bwry2bpp,
                          int src_x, int src_y) {
    if (!data || photo_width <= 0 || src_x < 0 || src_y < 0) return BLACK;
    if (bwry2bpp) {
        const int bpr = BytesPerRow2bpp(photo_width);
        const int offset = src_y * bpr + (src_x >> 2);
        if (offset < 0 || offset >= static_cast<int>(size)) return BLACK;
        const int shift = 6 - ((src_x & 0x03) * 2);
        const uint8_t color = (data[offset] >> shift) & 0x03;
        return static_cast<Color>(color);
    }

    const int bpr = BytesPerRow1bpp(photo_width);
    const int offset = src_y * bpr + (src_x >> 3);
    if (offset < 0 || offset >= static_cast<int>(size)) return BLACK;
    const int bit = 7 - (src_x & 0x07);
    return ((data[offset] >> bit) & 0x01) != 0 ? WHITE : BLACK;
}

}  // namespace

PhotoGalleryRenderer::PhotoGalleryRenderer()
    : mode_(kMemoryCardMode)
    , selected_index_(0)
    , showing_delete_dialog_(false)
    , delete_dialog_selected_(1)
    , current_photo_data_(nullptr)
    , current_photo_size_(0)
    , current_photo_width_(400)
    , current_photo_height_(300)
    , font_(&SourceHanSansSC_Regular_slim)
    , title_font_(&SourceHanSansSC_Medium_slim)
    , icon_font_(&font_zectrix_16_1) {
}

PhotoGalleryRenderer::~PhotoGalleryRenderer() {
    if (current_photo_data_) {
        free(current_photo_data_);
        current_photo_data_ = nullptr;
    }
}

void PhotoGalleryRenderer::Init(int width, int height) {
    width_ = width;
    height_ = height;
    needs_full_refresh_ = true;
    showing_delete_dialog_ = false;
    delete_dialog_selected_ = 1;
    // RawDrawUiManager re-runs Init() on every switch to this page. Only the
    // first one may pick the default view: resetting here sent every return
    // from Settings or AP transfer back to photo 1 in memory-card mode, and
    // the next deep-sleep commit then retained index 0, restarting the whole
    // slideshow from the beginning.
    if (!initialized_) {
        mode_ = kMemoryCardMode;
        selected_index_ = 0;
        initialized_ = true;
    }
    RefreshPhotoList();
}

void PhotoGalleryRenderer::Render(uint8_t* fb, int width, int height) {
    if (!fb) return;
    switch (mode_) {
        case kMemoryCardMode:
            RenderMemoryCardMode(fb, width, height);
            break;
        case kFullscreenMode:
            RenderFullscreenMode(fb, width, height);
            break;
    }
    if (showing_delete_dialog_) {
        RenderDeleteDialog(fb, width, height);
    }
    needs_full_refresh_ = false;
}

bool PhotoGalleryRenderer::HandleInput(const ButtonEvent& event) {
    if (showing_delete_dialog_) {
        switch (event.type) {
            case ButtonEvent::kUpClick:
            case ButtonEvent::kDownClick:
                delete_dialog_selected_ = delete_dialog_selected_ == 0 ? 1 : 0;
                needs_full_refresh_ = true;
                return true;
            case ButtonEvent::kBootClick:
                if (delete_dialog_selected_ == 0) {
                    DeleteSelectedPhoto();
                }
                showing_delete_dialog_ = false;
                delete_dialog_selected_ = 1;
                needs_full_refresh_ = true;
                return true;
            case ButtonEvent::kBootLongPress:
            case ButtonEvent::kBootDoubleClick:
                showing_delete_dialog_ = false;
                delete_dialog_selected_ = 1;
                needs_full_refresh_ = true;
                return true;
            default:
                return true;
        }
    }

    switch (event.type) {
        case ButtonEvent::kUpClick:
            if (selected_index_ > 0) {
                if (mode_ == kFullscreenMode) {
                    if (!SelectLoadableFrom(selected_index_ - 1, -1, false)) break;
                } else {
                    selected_index_--;
                    ClampSelection();
                }
                needs_full_refresh_ = true;
                return true;
            }
            break;
        case ButtonEvent::kDownClick:
            if (selected_index_ < GetPhotoCount() - 1) {
                if (mode_ == kFullscreenMode) {
                    if (!SelectLoadableFrom(selected_index_ + 1, 1, false)) break;
                } else {
                    selected_index_++;
                    ClampSelection();
                }
                needs_full_refresh_ = true;
                return true;
            }
            break;
        case ButtonEvent::kBootClick:
            if (mode_ == kMemoryCardMode) {
                ClampSelection();
                if (!EnterFullscreenMode()) return false;
            } else {
                mode_ = kMemoryCardMode;
            }
            needs_full_refresh_ = true;
            return true;
        case ButtonEvent::kBootDoubleClick:
            if (!photo_ids_.empty()) {
                showing_delete_dialog_ = true;
                delete_dialog_selected_ = 1;
                needs_full_refresh_ = true;
                return true;
            }
            break;
        default:
            break;
    }
    return false;
}

void PhotoGalleryRenderer::RefreshPhotoList(const char* preferred_id) {
    const int old_index = selected_index_;
    char wanted_id[16] = {};
    if (preferred_id && preferred_id[0] != '\0') {
        strlcpy(wanted_id, preferred_id, sizeof(wanted_id));
    } else if (selected_index_ >= 0 &&
               selected_index_ < static_cast<int>(photo_ids_.size())) {
        strlcpy(wanted_id, photo_ids_[selected_index_].id, sizeof(wanted_id));
    }
    photo_ids_.clear();

    std::vector<PhotoInfo> snapshot(PHOTO_MAX_PHOTOS);
    const int count = photo_list(snapshot.data(), static_cast<int>(snapshot.size()));
    for (int i = 0; i < count; i++) {
        const PhotoInfo& info = snapshot[i];
        PhotoEntry entry = {};
        memcpy(entry.id, info.id, sizeof(entry.id));
        memcpy(entry.title, info.title, sizeof(entry.title));
        memcpy(entry.date, info.date, sizeof(entry.date));
        memcpy(entry.location, info.location, sizeof(entry.location));
        memcpy(entry.body, info.body, sizeof(entry.body));
        entry.id[sizeof(entry.id) - 1] = '\0';
        entry.title[sizeof(entry.title) - 1] = '\0';
        entry.date[sizeof(entry.date) - 1] = '\0';
        entry.location[sizeof(entry.location) - 1] = '\0';
        entry.body[sizeof(entry.body) - 1] = '\0';
        entry.width = info.width;
        entry.height = info.height;
        entry.file_size = info.file_size;
        photo_ids_.push_back(entry);
    }
    selected_index_ = old_index;
    bool restored_by_id = false;
    if (wanted_id[0] != '\0') {
        for (int i = 0; i < static_cast<int>(photo_ids_.size()); ++i) {
            if (strcmp(photo_ids_[i].id, wanted_id) == 0) {
                selected_index_ = i;
                restored_by_id = true;
                break;
            }
        }
    }
    ClampSelection();

    if (mode_ == kFullscreenMode) {
        if (photo_ids_.empty() ||
            !SelectLoadableFrom(selected_index_, 1, true)) {
            // Deleting the final photo is an ordinary empty-album transition,
            // not an image-decoding error.
            LoadPhotoData(-1);
            mode_ = kMemoryCardMode;
        }
    }
    ESP_LOGI(kTag, "RefreshPhotoList: storage_count=%d visible_count=%d selected=%d",
             count, static_cast<int>(photo_ids_.size()), selected_index_);
    if (wanted_id[0] != '\0' && !restored_by_id) {
        ESP_LOGI(kTag, "Selected photo %s disappeared; fell back to index=%d",
                 wanted_id, selected_index_);
    }
}

void PhotoGalleryRenderer::SetSelectedIndex(int index) {
    if (photo_ids_.empty()) {
        selected_index_ = 0;
        return;
    }
    selected_index_ = std::max(0, std::min(index, static_cast<int>(photo_ids_.size()) - 1));
    if (mode_ == kFullscreenMode) {
        SelectLoadableFrom(selected_index_, 1, true);
    }
}

bool PhotoGalleryRenderer::SetSelectedById(const char* id) {
    if (!id || id[0] == '\0') return false;
    for (int i = 0; i < static_cast<int>(photo_ids_.size()); ++i) {
        if (strcmp(photo_ids_[i].id, id) == 0) {
            if (i == selected_index_ && mode_ == kFullscreenMode &&
                current_photo_data_ && current_photo_size_ > 0) {
                return true;
            }
            const int old_index = selected_index_;
            selected_index_ = i;
            if (mode_ == kFullscreenMode && !LoadPhotoData(i)) {
                ESP_LOGW(kTag, "Selected photo is unavailable: id=%s", id);
                SelectLoadableFrom(old_index, 1, true);
                return false;
            }
            return true;
        }
    }
    return false;
}

bool PhotoGalleryRenderer::EnterFullscreenMode() {
    if (photo_ids_.empty()) return false;
    showing_delete_dialog_ = false;
    if (mode_ == kFullscreenMode && current_photo_data_ && current_photo_size_ > 0) {
        return true;
    }
    if (!SelectLoadableFrom(selected_index_, 1, true)) {
        mode_ = kMemoryCardMode;
        return false;
    }
    mode_ = kFullscreenMode;
    return true;
}

bool PhotoGalleryRenderer::SelectNext(bool wrap) {
    const int count = GetPhotoCount();
    if (count <= 1) return false;

    int next = selected_index_ + 1;
    if (next >= count) {
        if (!wrap) return false;
        next = 0;
    }

    if (!SelectLoadableFrom(next, 1, wrap)) return false;
    needs_full_refresh_ = true;
    ESP_LOGI(kTag, "Slideshow next photo: %d/%d", selected_index_ + 1, count);
    return true;
}

bool PhotoGalleryRenderer::IsCurrentPhotoBwry2bpp() const {
    return IsBwry2bppImage(current_photo_width_, current_photo_height_, current_photo_size_);
}

// The browse view is drawn like the planner: black header with the photo
// mark, the position and the battery; a red panel with the photo's text; the
// photo in a black frame; the shared key-hint footer.
void PhotoGalleryRenderer::RenderMemoryCardMode(uint8_t* fb, int width, int height) {
    const lv_font_t* pixel = &planner_pixel_16;
    auto fill = [&](int x, int y, int w, int h, Color c) { DrawRect(fb, width, {x, y, w, h}, c); };
    auto text = [&](int x, int y, const std::string& value, Color c) {
        DrawText(fb, width, x, y, value.c_str(), pixel, c, height);
    };
    SetFramebufferHeightHint(height);
    memset(fb, 0x55, (width + 3) / 4 * height);

    fill(0, 0, width, 40, BLACK);
    // A landscape print: yellow chip, black frame, a red sun and two hills.
    fill(12, 7, 26, 26, YELLOW);
    DrawRectBorder(fb, width, {15, 11, 20, 18}, 2, BLACK);
    fill(26, 14, 4, 4, RED);
    for (int i = 0; i < 6; ++i) fill(18 + i, 25 - i, 2, 2 + i, BLACK);
    for (int i = 0; i < 5; ++i) fill(24 + i, 22 + i, 2, 5 - i, BLACK);
    text(48, 12, "相册", WHITE);
    if (!photo_ids_.empty()) {
        text(92, 12, std::to_string(selected_index_ + 1) + " / " + std::to_string(GetPhotoCount()), YELLOW);
    }
    DrawHeaderStatus(fb, width, height, 390, 8, indicators_);

    constexpr int kPanelX = 8, kPanelY = 48, kPanelW = 152, kPanelH = 216;
    constexpr int kPhotoX = 168, kPhotoW = 224;
    fill(kPanelX, kPanelY, kPanelW, kPanelH, RED);
    const int text_w = kPanelW - 20;
    if (photo_ids_.empty()) {
        text(18, 60, "暂无回忆", WHITE);
        int y = 92;
        for (const auto& line : WrapText("长按下键，选网页管理，用手机上传照片。", pixel, text_w, 6)) {
            text(18, y, line, WHITE);
            y += 22;
        }
        RenderPhotoInRect(fb, width, PhotoEntry{}, kPhotoX, kPanelY, kPhotoW, kPanelH, false);
        DrawFooterHints(fb, width, height, {{"按住 BOOT", "说话"}, {"长按下", "菜单"}});
        return;
    }

    const PhotoEntry& entry = photo_ids_[selected_index_];
    fill(16, 56, 72, 22, YELLOW);
    text(20, 59, "往年今日", BLACK);
    int y = 88;
    for (const auto& line : WrapText(entry.title[0] ? entry.title : "那年今日", pixel, text_w, 2)) {
        text(18, y, line, WHITE);
        y += 20;
    }
    y += 6;
    for (const auto& line : WrapText(entry.body[0] ? entry.body : "暂无文案", pixel, text_w, 4)) {
        text(18, y, line, WHITE);
        y += 20;
    }
    fill(kPanelX, kPanelY + kPanelH - 40, kPanelW, 40, YELLOW);
    text(16, kPanelY + kPanelH - 38,
         FitTextToWidth(entry.date[0] ? entry.date : "日期未知", pixel, text_w), BLACK);
    text(16, kPanelY + kPanelH - 19,
         FitTextToWidth(entry.location[0] ? entry.location : "地点未知", pixel, text_w), BLACK);

    RenderPhotoInRect(fb, width, entry, kPhotoX, kPanelY, kPhotoW, kPanelH, false);
    DrawFooterHints(fb, width, height, {{"上下", "翻页"}, {"BOOT", "全屏"}, {"按住 BOOT", "说话"}, {"长按下", "菜单"}});
}

void PhotoGalleryRenderer::RenderPhotoInRect(uint8_t* fb, int fb_width, const PhotoEntry& entry,
                                             int x, int y, int w, int h, bool invert) {
    (void)invert;
    DrawRect(fb, fb_width, {x, y, w, h}, WHITE);
    DrawRectBorder(fb, fb_width, {x, y, w, h}, 2, BLACK);

    if (entry.file_size == 0) {
        const char* label = "无图片";
        const int tw = MeasureTextWidth(label, &planner_pixel_16);
        DrawText(fb, fb_width, x + (w - tw) / 2, y + (h - 16) / 2, label, &planner_pixel_16, BLACK, 300);
        return;
    }

    uint8_t* photo_buf = static_cast<uint8_t*>(malloc(entry.file_size));
    if (!photo_buf) {
        return;
    }
    int bytes_read = photo_load(entry.id, photo_buf, entry.file_size);
    if (bytes_read <= 0 || entry.width <= 0 || entry.height <= 0) {
        free(photo_buf);
        return;
    }

    const bool bwry2bpp = IsBwry2bppImage(entry.width, entry.height, bytes_read);
    const bool mono1bpp = IsMono1bppImage(entry.width, entry.height, bytes_read);
    if (!bwry2bpp && !mono1bpp) {
        free(photo_buf);
        return;
    }

    const int inner_x = x + 4;
    const int inner_y = y + 4;
    const int inner_w = w - 8;
    const int inner_h = h - 8;

    // Cover mode: photo fills the entire area (width or height touches edges)
    // Choose scale that makes photo cover the whole rect, may crop overflow
    const int draw_w_by_h = entry.height > 0 ? (inner_h * entry.width) / entry.height : inner_w;
    const int draw_h_by_w = entry.width > 0 ? (inner_w * entry.height) / entry.width : inner_h;

    // Use max to fill at least one dimension completely (cover mode)
    const int draw_w = std::max(inner_w, draw_w_by_h);
    const int draw_h = std::max(inner_h, draw_h_by_w);

    // Center the photo, overflow will be clipped by the frame border
    const int draw_x = inner_x + (inner_w - draw_w) / 2;
    const int draw_y = inner_y + (inner_h - draw_h) / 2;

    // Render with nearest-neighbor scaling
    for (int ty = 0; ty < draw_h; ++ty) {
        int src_y = (ty * entry.height) / draw_h;
        if (src_y >= entry.height) break;
        for (int tx = 0; tx < draw_w; ++tx) {
            int src_x = (tx * entry.width) / draw_w;
            if (src_x >= entry.width) break;
            Color src_color = ReadPhotoPixelColor(photo_buf, bytes_read, entry.width, bwry2bpp, src_x, src_y);
            // Only draw if inside the visible frame (clip overflow)
            if (draw_x + tx >= inner_x && draw_x + tx < inner_x + inner_w &&
                draw_y + ty >= inner_y && draw_y + ty < inner_y + inner_h) {
                set_pixel(fb, fb_width, draw_x + tx, draw_y + ty, src_color);
            }
        }
    }
    free(photo_buf);
}

void PhotoGalleryRenderer::RenderFullscreenMode(uint8_t* fb, int width, int height) {
    DrawRect(fb, width, {0, 0, width, height}, WHITE);

    if (photo_ids_.empty() || !current_photo_data_ || current_photo_size_ == 0) {
        const char* label = "暂无可用照片";
        const int tw = MeasureTextWidth(label, &planner_pixel_16);
        DrawText(fb, width, (width - tw) / 2, height / 2 - 8, label, &planner_pixel_16, BLACK, height);
        return;
    }

    const bool bwry2bpp = IsBwry2bppImage(current_photo_width_, current_photo_height_, current_photo_size_);
    const int photo_byte_width = bwry2bpp ? BytesPerRow2bpp(current_photo_width_)
                                          : BytesPerRow1bpp(current_photo_width_);
    const int expected_rows = (bwry2bpp || IsMono1bppImage(current_photo_width_, current_photo_height_, current_photo_size_))
                                  ? std::min<int>(current_photo_height_, current_photo_size_ / photo_byte_width)
                                  : 0;
    int start_y = (height - expected_rows) / 2;
    if (start_y < 0) start_y = 0;

    const int draw_w = std::min(width, current_photo_width_);
    const int start_x = std::max(0, (width - draw_w) / 2);
    for (int row = 0; row < expected_rows && (start_y + row) < height; row++) {
        for (int tx = 0; tx < draw_w; ++tx) {
            const Color src_color = ReadPhotoPixelColor(current_photo_data_, current_photo_size_,
                                                        current_photo_width_, bwry2bpp, tx, row);
            set_pixel(fb, width, start_x + tx, start_y + row, src_color);
        }
    }

}

void PhotoGalleryRenderer::RenderDeleteDialog(uint8_t* fb, int width, int height) {
    if (!fb) return;
    // A dialog is interactive even over a full-screen photo: draw it on the
    // yellow-paper palette so the fast preview matches the colour frame.
    ScopedThemeSurface surface(ThemeSurface::Interactive);
    const auto& theme = ThemeManager::Get();
    const Color paper = theme.Style(ThemeToken::BackgroundPrimary).bg;
    const Color ink = theme.Style(ThemeToken::TextPrimary).fg;
    const Color accent = theme.Style(ThemeToken::Danger).bg;
    const PaintStyle selected_style = theme.Component(ComponentRole::ButtonSelected);

    const int dialog_w = 292;
    const int dialog_h = 156;
    const int dialog_x = (width - dialog_w) / 2;
    const int dialog_y = (height - dialog_h) / 2;

    DrawRoundRect(fb, width, height, {dialog_x - 4, dialog_y - 4, dialog_w + 8, dialog_h + 8}, 16,
                  paper, paper, 1);
    DrawRoundRect(fb, width, height, {dialog_x, dialog_y, dialog_w, dialog_h}, 12, paper, ink, 2);

    // Title with a trash glyph in the danger accent.
    const char* trash = "\xef\x80\x94";  // U+F014
    const int title_cy = dialog_y + 26;
    DrawText(fb, width, dialog_x + 18, InkCenteredTextTopY(&fa_settings_16, trash, title_cy, 0),
             trash, &fa_settings_16, accent, height);
    DrawText(fb, width, dialog_x + 42, InkCenteredTextTopY(title_font_, "删除照片", title_cy, 0),
             "删除照片", title_font_, ink, height);
    DrawText(fb, width, dialog_x + 18,
             InkCenteredTextTopY(font_, "照片删除后无法恢复。", title_cy + 30, 0),
             "照片删除后无法恢复。", font_, ink, height);

    // Buttons: the focused one is filled -- the danger accent for 删除, ink for
    // 取消 -- the other is an outline.
    const char* labels[] = {"删除", "取消"};
    const int button_w = 120;
    const int button_h = 32;
    const int gap = 16;
    const int button_y = dialog_y + 86;
    const int start_x = dialog_x + (dialog_w - button_w * 2 - gap) / 2;
    for (int i = 0; i < 2; ++i) {
        const Rect r{start_x + i * (button_w + gap), button_y, button_w, button_h};
        const bool selected = delete_dialog_selected_ == i;
        Color fill = paper;
        Color text = ink;
        if (selected) {
            fill = i == 0 ? accent : selected_style.bg;
            text = paper;
        }
        DrawRoundRect(fb, width, height, r, button_h / 2, fill, selected ? fill : ink, 2);
        const int label_w = MeasureTextWidth(labels[i], font_);
        DrawText(fb, width, r.x + (r.w - label_w) / 2,
                 InkCenteredTextTopYInBox(font_, labels[i], r.y, r.h, 0), labels[i], font_, text,
                 height);
    }

    const char* hint = "UP/DN 切换  BOOT 确认";
    const int hint_w = MeasureTextWidth(hint, font_);
    DrawText(fb, width, dialog_x + (dialog_w - hint_w) / 2,
             InkCenteredTextTopYInBox(font_, hint, dialog_y + dialog_h - 30, 22, 0), hint, font_,
             ink, height);
}

bool PhotoGalleryRenderer::LoadPhotoData(int index) {
    if (index < 0) {
        if (current_photo_data_) {
            free(current_photo_data_);
            current_photo_data_ = nullptr;
        }
        current_photo_size_ = 0;
        return false;
    }
    if (index >= static_cast<int>(photo_ids_.size())) return false;

    const PhotoEntry& info = photo_ids_[index];
    if (info.file_size == 0 || info.width == 0 || info.height == 0) return false;
    // Load transactionally.  A slideshow advance is allowed to skip a corrupt
    // or temporarily unreadable entry, but it must not destroy the photo which
    // is already known to be displayable.  The old implementation freed the
    // current buffer before every attempt; if every candidate failed (for
    // example under temporary memory pressure), fullscreen mode was left with
    // no image and the following forced refresh replaced the good photo with
    // an empty/intermediate frame.
    uint8_t* candidate = static_cast<uint8_t*>(malloc(info.file_size));
    if (!candidate) {
        ESP_LOGW(kTag, "Keeping current photo: allocation failed for id=%s size=%u",
                 info.id, static_cast<unsigned>(info.file_size));
        return false;
    }

    int bytes_read = photo_load(info.id, candidate, info.file_size);
    if (bytes_read > 0 &&
        (IsBwry2bppImage(info.width, info.height, bytes_read) ||
         IsMono1bppImage(info.width, info.height, bytes_read))) {
        if (current_photo_data_) {
            free(current_photo_data_);
        }
        current_photo_data_ = candidate;
        current_photo_size_ = bytes_read;
        current_photo_width_ = info.width;
        current_photo_height_ = info.height;
        return true;
    }
    ESP_LOGW(kTag, "Skipping unreadable photo id=%s bytes=%d expected=%u",
             info.id, bytes_read, static_cast<unsigned>(info.file_size));
    free(candidate);
    return false;
}

bool PhotoGalleryRenderer::SelectLoadableFrom(int start, int direction, bool wrap) {
    const int count = GetPhotoCount();
    if (count <= 0 || direction == 0) return false;

    int index = start;
    for (int attempt = 0; attempt < count; ++attempt) {
        if (index < 0 || index >= count) {
            if (!wrap) return false;
            index = index < 0 ? count - 1 : 0;
        }
        if (LoadPhotoData(index)) {
            selected_index_ = index;
            return true;
        }
        index += direction;
    }
    return false;
}

void PhotoGalleryRenderer::DeleteSelectedPhoto() {
    if (selected_index_ < 0 || selected_index_ >= static_cast<int>(photo_ids_.size())) return;
    char id[16] = {};
    strlcpy(id, photo_ids_[selected_index_].id, sizeof(id));
    if (photo_delete(id) == 0) {
        ESP_LOGI(kTag, "Deleted photo id=%s", id);
        RefreshPhotoList();
    } else {
        ESP_LOGW(kTag, "Failed to delete photo id=%s", id);
    }
}

void PhotoGalleryRenderer::ClampSelection() {
    int count = GetPhotoCount();
    if (count == 0) {
        selected_index_ = 0;
    } else if (selected_index_ >= count) {
        selected_index_ = count - 1;
    } else if (selected_index_ < 0) {
        selected_index_ = 0;
    }
}

}  // namespace rawdraw
