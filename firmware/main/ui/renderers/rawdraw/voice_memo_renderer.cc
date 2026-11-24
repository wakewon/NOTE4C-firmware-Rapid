#include "voice_memo_renderer.h"

#include "rawdraw/planner_font.h"
#include "rawdraw/rawdraw.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <ctime>

namespace rawdraw {
namespace {
using Activity = voice::Activity;
constexpr int kLinesPerPage = 7;

struct Canvas {
    uint8_t* fb;
    int w, h;
    void Fill(int x, int y, int width, int height, Color c) const {
        DrawRect(fb, w, {x, y, width, height}, c);
    }
    void Text(int x, int y, const std::string& value, Color c = BLACK) const {
        DrawText(fb, w, x, y, value.c_str(), &planner_pixel_16, c, h);
    }
    void Right(int x, int y, const std::string& value, Color c = BLACK) const {
        Text(x - MeasureTextWidth(value.c_str(), &planner_pixel_16), y, value, c);
    }
};

std::vector<std::string> Lines(const std::string& text, int width) {
    std::vector<std::string> result;
    const char* p = text.c_str();
    const char* start = p;
    int line_width = 0;
    while (*p) {
        const char* next = p;
        const uint32_t ch = utf8_next(&next);
        if (ch == '\n' || ch == '\r') {
            result.emplace_back(start, p);
            if (ch == '\r' && *next == '\n') ++next;
            start = next;
            line_width = 0;
        } else {
            lv_font_glyph_dsc_t g{};
            const int advance = lv_font_get_glyph_dsc(&planner_pixel_16, &g, ch, 0) ? g.adv_w : 16;
            if (line_width && line_width + advance > width) {
                result.emplace_back(start, p);
                start = p;
                line_width = 0;
            }
            line_width += advance;
        }
        p = next;
    }
    if (p != start || result.empty()) result.emplace_back(start, p);
    return result;
}

std::string FirstLine(const std::string& text, int width) {
    auto lines = Lines(text, width);
    if (lines.size() == 1) return lines.front();
    return Lines(lines.front(), width - 16).front() + "…";
}

std::string Recorded(const voice::Memo& memo) {
    std::time_t timestamp = static_cast<std::time_t>(memo.created);
    std::tm local{};
    if (timestamp < 1577836800 || !localtime_r(&timestamp, &local)) return "未校时录音";
    char out[24];
    std::strftime(out, sizeof(out), "%m/%d  %H:%M", &local);
    return out;
}

std::string Duration(const voice::Memo& memo) {
    const int seconds = std::max(0, (memo.duration_ms + 500) / 1000);
    char out[20];
    std::snprintf(out, sizeof(out), "%d:%02d", seconds / 60, seconds % 60);
    return out;
}

std::string DraftWhen(const planner::Task& task) {
    char out[48];
    const int date = task.date;
    if (!planner::ValidDate(date)) return "日期待核对";
    std::snprintf(out, sizeof(out), "%04d/%02d/%02d", date / 10000, date / 100 % 100, date % 100);
    if (task.minutes < 0) return std::string(out) + "  全天";
    char hour[14];
    std::snprintf(hour, sizeof(hour), "  %02d:%02d", task.minutes / 60, task.minutes % 60);
    return std::string(out) + hour;
}

void Row(const Canvas& c, int y, int h, const std::string& label, const std::string& detail, bool focus) {
    c.Fill(8, y, 384, h - 2, focus ? RED : WHITE);
    c.Fill(8, y, 22, h - 2, focus ? BLACK : YELLOW);
    if (focus) c.Text(14, y + (h - 18) / 2, ">", YELLOW);
    const int baseline = y + (h - 18) / 2;
    c.Text(39, baseline, label, focus ? WHITE : BLACK);
    c.Right(382, baseline, detail, focus ? WHITE : BLACK);
    if (!focus) c.Fill(30, y + h - 3, 362, 1, BLACK);
}

void Footer(const Canvas& c, const char* text) {
    c.Fill(0, 274, 400, 26, BLACK);
    c.Text(10, 279, text, YELLOW);
}

void Band(const Canvas& c, const std::string& label, const std::string& meta = {}) {
    c.Fill(0, 43, 400, 29, YELLOW);
    c.Text(10, 50, label);
    c.Right(390, 50, meta);
}

const char* ActivityLabel(Activity activity) {
    switch (activity) {
        case Activity::Recording: return "正在录音";
        case Activity::Playing: return "正在回听";
        case Activity::Transcribing: return "正在转写";
        case Activity::Extracting: return "正在提取待办";
        case Activity::Speaking: return "正在朗读";
        default: return "";
    }
}

bool CanStop(Activity activity) {
    return activity == Activity::Recording || activity == Activity::Playing || activity == Activity::Speaking;
}

void Transport(const Canvas& c, Activity activity) {
    c.Fill(9, 84, 80, 92, RED);
    constexpr int wave[] = {14,32,48,28,62,36,18};
    for (size_t i = 0; i < std::size(wave); ++i) c.Fill(19 + i * 9, 129 - wave[i] / 2, 5, wave[i], WHITE);
    c.Text(106, 96, ActivityLabel(activity));
    const char* tip = activity == Activity::Recording ? "短按 BOOT 结束并保存" :
                      CanStop(activity) ? "短按 BOOT 停止" : "完成后会更新此页";
    c.Text(106, 126, tip);
    if (activity == Activity::Recording) c.Text(106, 152, "单段上限 30 秒");
}

void Choice(const Canvas& c, bool yes, const char* positive) {
    c.Fill(10, 228, 179, 39, yes ? WHITE : BLACK);
    c.Text(64, 240, "取消", yes ? BLACK : YELLOW);
    c.Fill(201, 228, 189, 39, yes ? RED : WHITE);
    c.Text(244, 240, positive, yes ? WHITE : BLACK);
    if (yes) c.Fill(9, 266, 180, 1, BLACK);
    else c.Fill(201, 266, 189, 1, BLACK);
}
}  // namespace

void VoiceMemoRenderer::Init(int, int) {
    screen_ = Screen::List;
    loaded_ = false;
    Reload();
}

bool VoiceMemoRenderer::Changed() const {
    return !loaded_ || revision_ != voice::MemoRevision();
}

const voice::Memo* VoiceMemoRenderer::Selected() const {
    auto it = std::find_if(state_.memos.begin(), state_.memos.end(),
        [this](const voice::Memo& memo) { return memo.id == selected_id_; });
    return it == state_.memos.end() ? nullptr : &*it;
}

void VoiceMemoRenderer::Reload() {
    if (!Changed()) return;
    // Read the counter first. A worker finishing during the copy will be noticed
    // on the next tick. All rendering and button handling stay on the UI task.
    revision_ = voice::MemoRevision();
    const auto old_activity = state_.activity;
    const bool had_text = Selected() && !Selected()->transcript.empty();
    const auto old_draft = state_.draft_id;
    state_ = voice::GetMemoState();
    loaded_ = true;
    if (selected_id_ && !Selected()) {
        screen_ = Screen::List;
        selected_id_ = 0;
    }
    if (awaiting_record_ && state_.activity == Activity::Idle) {
        if (!state_.memos.empty() && state_.memos.front().id != previous_newest_) selected_id_ = state_.memos.front().id;
        awaiting_record_ = false;
    }
    if (state_.draft_id && (old_draft != state_.draft_id || old_activity == Activity::Extracting)) {
        screen_ = Screen::Draft;
        selected_id_ = state_.draft_id;
        confirm_ = false;
    } else if (screen_ == Screen::Draft && state_.draft_id != selected_id_) {
        screen_ = Selected() ? Screen::Actions : Screen::List;
    }
    if (old_activity == Activity::Transcribing && state_.activity == Activity::Idle &&
        !had_text && screen_ == Screen::Actions && Selected() && !Selected()->transcript.empty()) {
        screen_ = Screen::Transcript;
        text_page_ = 0;
    }
}

std::vector<VoiceMemoRenderer::Action> VoiceMemoRenderer::Actions() const {
    std::vector<Action> actions{Action::Play};
    if (const auto* memo = Selected(); memo && !memo->transcript.empty()) {
        actions.push_back(Action::Read);
        actions.push_back(Action::Extract);
        if (state_.draft_id == selected_id_) actions.push_back(Action::Draft);
        actions.push_back(Action::Speak);
    } else {
        actions.push_back(Action::Transcribe);
    }
    actions.push_back(Action::Delete);
    return actions;
}

const char* VoiceMemoRenderer::ActionLabel(Action action) {
    switch (action) {
        case Action::Play: return "回听原音";
        case Action::Transcribe: return "转写录音";
        case Action::Read: return "查看转写全文";
        case Action::Extract: return "从文字提取待办";
        case Action::Draft: return "核对待办建议";
        case Action::Speak: return "朗读转写文字";
        case Action::Delete: return "删除这条备忘";
    }
    return "";
}

void VoiceMemoRenderer::RunAction(Action action) {
    switch (action) {
        case Action::Play: voice::PlayMemo(selected_id_); break;
        case Action::Transcribe: voice::TranscribeMemo(selected_id_); break;
        case Action::Speak: voice::SpeakMemo(selected_id_); break;
        case Action::Extract: voice::ExtractMemo(selected_id_); break;
        case Action::Read: screen_ = Screen::Transcript; text_page_ = 0; break;
        case Action::Draft: screen_ = Screen::Draft; confirm_ = false; break;
        case Action::Delete: screen_ = Screen::Delete; confirm_ = false; break;
    }
}

void VoiceMemoRenderer::Leave() {
    // This may also be called on opening the desktop menu. Finalize the WAV
    // before the microphone disappears from view. Network jobs continue.
    if (voice::MemoBusy()) {
        const auto activity = voice::GetMemoState().activity;
        if (CanStop(activity)) voice::StopAudio();
    }
}

bool VoiceMemoRenderer::HandleInput(const ButtonEvent& event) {
    const bool changed = Changed();
    if (changed) Reload();
    const auto key = event.type;
    const bool activate = key == ButtonEvent::kBootClick;
    const bool back = key == ButtonEvent::kUpLongPress || key == ButtonEvent::kBootLongPress;
    const int step = key == ButtonEvent::kUpClick ? -1 : key == ButtonEvent::kDownClick ? 1 : 0;
    if (state_.activity != Activity::Idle) {
        if (CanStop(state_.activity) && (activate || back)) voice::StopAudio();
        return true;
    }
    // A stop always applies to the live transport. Other actions must match
    // the idle list or confirmation the user last saw on the panel.
    if (changed) return true;
    if (back && screen_ != Screen::List) {
        screen_ = screen_ == Screen::Actions ? Screen::List : Screen::Actions;
        return true;
    }
    if (screen_ == Screen::List) {
        const int count = static_cast<int>(state_.memos.size()) + 1;
        if (step) {
            const auto* selected = Selected();
            const int current = selected ? static_cast<int>(selected - state_.memos.data()) + 1 : 0;
            const int next = (current + step + count) % count;
            selected_id_ = next ? state_.memos[next - 1].id : 0;
        } else if (activate && selected_id_) {
            screen_ = Screen::Actions;
            action_index_ = 0;
        } else if (activate) {
            previous_newest_ = state_.memos.empty() ? 0 : state_.memos.front().id;
            awaiting_record_ = voice::StartRecording();
        }
    } else if (screen_ == Screen::Actions) {
        const auto actions = Actions();
        const int count = static_cast<int>(actions.size());
        action_index_ = (std::min(action_index_, count - 1) + step + count) % count;
        if (activate) RunAction(actions[action_index_]);
    } else if (screen_ == Screen::Transcript) {
        const auto* memo = Selected();
        const int count = memo ? (int(Lines(memo->transcript, 374).size()) + kLinesPerPage - 1) / kLinesPerPage : 1;
        text_page_ = std::clamp(text_page_ + step, 0, count - 1);
        if (activate) screen_ = Screen::Actions;
    } else {
        if (step) confirm_ = !confirm_;
        if (activate) {
            if (screen_ == Screen::Draft) {
                if (!confirm_) voice::CancelDraft();
                else if (!voice::ConfirmDraft(selected_id_)) return true;
                screen_ = Screen::Actions;
            } else if (!confirm_) {
                screen_ = Screen::Actions;
            } else if (voice::DeleteMemo(selected_id_)) {
                screen_ = Screen::List;
                selected_id_ = 0;
            }
        }
    }
    return true;
}

void VoiceMemoRenderer::Render(uint8_t* fb, int w, int h) {
    if (!fb || w != 400 || h != 300) return;
    Reload();
    const Canvas c{fb, w, h};
    SetFramebufferHeightHint(h);
    std::memset(fb, 0x55, w * h / 4);
    c.Fill(0, 0, 400, 43, BLACK);
    c.Fill(10, 8, 28, 27, RED);
    for (int i = 0; i < 4; ++i) {
        constexpr int lengths[]{8, 18, 14, 8};
        c.Fill(15 + 5 * i, 21 - lengths[i] / 2, 3, lengths[i], WHITE);
    }
    c.Text(48, 14, "语音备忘", WHITE);
    c.Right(390, 14, std::to_string(state_.memos.size()) + " / 12 条", YELLOW);
    const auto* memo = Selected();
    const std::string stamp = memo ? Recorded(*memo) : "";
    const auto show_notice = [&](const char* fallback) {
        const bool notice = !state_.notice.empty();
        const std::string message = notice ? state_.notice : fallback;
        if (message.empty()) return;
        const auto lines = Lines(message, 376);
        c.Fill(8, 232, 384, 37, notice ? YELLOW : WHITE);
        c.Text(14, 235, lines[0]);
        if (lines.size() > 1) c.Text(14, 252, lines.size() == 2 ? lines[1] : FirstLine(lines[1] + "…", 376));
    };
    if (state_.activity != Activity::Idle) {
        Band(c, "当前操作", state_.activity == Activity::Recording ? "本机录音" : "");
        Transport(c, state_.activity);
        show_notice("");
        Footer(c, state_.activity == Activity::Recording ? "BOOT 停止并保存     长按下 菜单" :
                  CanStop(state_.activity) ? "BOOT 停止     长按下 菜单" : "长按下 菜单");
        return;
    }
    if (screen_ == Screen::List || !memo) {
        Band(c, "本机录音", "最新在前");
        const bool focus = selected_id_ == 0;
        c.Fill(8, 79, 384, 39, focus ? RED : BLACK);
        c.Text(18, 91, focus ? ">  录一条" : "   录一条", focus ? WHITE : YELLOW);
        c.Right(382, 91, "最长 30 秒", WHITE);
        if (state_.memos.empty()) {
            c.Text(16, 141, "还没有录音");
            c.Text(16, 172, "按 BOOT 开始，再按一次保存。");
            show_notice("录音和回听可离线使用。");
        } else {
            const int index = memo ? static_cast<int>(memo - state_.memos.data()) : -1;
            const int start = std::max(0, index - 2);
            for (int i = start; i < std::min<int>(start + 3, state_.memos.size()); ++i) {
                const auto& row = state_.memos[i];
                const std::string label = row.transcript.empty() ? Recorded(row) : FirstLine(row.transcript, 244);
                Row(c, 124 + 35 * (i - start), 34, label, Duration(row), i == index);
            }
            show_notice("");
        }
        Footer(c, "上下 选择    BOOT 打开    长按下 菜单");
    } else if (screen_ == Screen::Actions) {
        const auto actions = Actions();
        action_index_ = std::clamp(action_index_, 0, int(actions.size()) - 1);
        Band(c, stamp + "   " + Duration(*memo), std::to_string(action_index_ + 1) + " / " + std::to_string(actions.size()));
        const int start = std::max(0, action_index_ - 3);
        for (int i = start; i < std::min<int>(start + 4, actions.size()); ++i) {
            const auto action = actions[i];
            const bool online = action == Action::Extract || action == Action::Transcribe || action == Action::Speak;
            Row(c, 78 + (i - start) * 37, 36, ActionLabel(action), online ? "联网" : "", i == action_index_);
        }
        show_notice("云端需连接 Wi-Fi。密钥在设置的「语音配置热点」中填写。");
        Footer(c, "上下 选择    BOOT 执行    长按上 返回");
    } else if (screen_ == Screen::Transcript) {
        const auto lines = Lines(memo->transcript, 374);
        const int pages = (int(lines.size()) + kLinesPerPage - 1) / kLinesPerPage;
        text_page_ = std::clamp(text_page_, 0, pages - 1);
        Band(c, "转写全文", std::to_string(text_page_ + 1) + " / " + std::to_string(pages));
        for (int i = text_page_ * kLinesPerPage; i < std::min<int>((text_page_ + 1) * kLinesPerPage, lines.size()); ++i)
            c.Text(12, 86 + (i % kLinesPerPage) * 25, lines[i]);
        Footer(c, "上下 翻页    BOOT 返回    长按下 菜单");
    } else if (screen_ == Screen::Draft) {
        Band(c, "核对待办建议", "确认后写入日程");
        c.Fill(8, 80, 384, 28, RED);
        c.Text(16, 86, DraftWhen(state_.draft), WHITE);
        const auto lines = Lines(state_.draft.title, 366);
        for (int i = 0; i < std::min<int>(3, lines.size()); ++i) c.Text(15, 119 + i * 22, lines[i]);
        if (!state_.notice.empty()) c.Text(15, 195, FirstLine(state_.notice, 366));
        Choice(c, confirm_, "加入日程");
        Footer(c, "上下 选择    BOOT 确认    长按上 返回");
    } else {
        Band(c, "删除备忘", "不可撤销");
        c.Fill(9, 89, 5, 98, RED);
        c.Text(28, 96, stamp + "    " + Duration(*memo));
        c.Text(28, 130, "删除这条录音及其转写文字？");
        if (!state_.notice.empty()) c.Text(18, 192, FirstLine(state_.notice, 366));
        Choice(c, confirm_, "删除录音");
        Footer(c, "上下 选择    BOOT 确认    长按上 返回");
    }
}

}  // namespace rawdraw
