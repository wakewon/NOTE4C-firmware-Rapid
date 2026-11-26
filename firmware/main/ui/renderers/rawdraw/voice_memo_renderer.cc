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

std::string When(const planner::Task& item) {
    char stamp[48];
    std::snprintf(stamp, sizeof(stamp), "%04d/%02d/%02d", item.date / 10000,
                  item.date / 100 % 100, item.date % 100);
    std::string when(stamp);
    if (item.minutes < 0) return when + "  全天";
    std::snprintf(stamp, sizeof(stamp), "  %02d:%02d", item.minutes / 60, item.minutes % 60);
    when += stamp;
    if (item.end_date) {
        when += " - ";
        if (item.end_date != item.date) {
            std::snprintf(stamp, sizeof(stamp), "%04d/%02d/%02d ", item.end_date / 10000,
                          item.end_date / 100 % 100, item.end_date % 100);
            when += stamp;
        }
        std::snprintf(stamp, sizeof(stamp), "%02d:%02d", item.end_minutes / 60, item.end_minutes % 60);
        when += stamp;
    }
    return when;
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

void Footer(const Canvas& c, const KeyHints& hints) {
    DrawFooterHints(c.fb, c.w, c.h, hints);
}

void Band(const Canvas& c, const std::string& label, const std::string& meta = {}) {
    c.Fill(0, 43, 400, 29, YELLOW);
    c.Text(10, 50, label);
    c.Right(390, 50, meta);
}

// Saving, transcribing and extracting share one label: each distinct label
// is a waveform, and the three follow each other within seconds.
const char* ActivityLabel(Activity activity) {
    switch (activity) {
        case Activity::Recording: return "正在录音";
        case Activity::Connecting: return "正在连接 Wi-Fi";
        case Activity::Saving:
        case Activity::Transcribing:
        case Activity::Extracting: return "正在识别并整理";
        default: return "";
    }
}

void Transport(const Canvas& c, Activity activity) {
    c.Fill(9, 84, 80, 92, RED);
    constexpr int wave[] = {14,32,48,28,62,36,18};
    for (size_t i = 0; i < std::size(wave); ++i) c.Fill(19 + i * 9, 129 - wave[i] / 2, 5, wave[i], WHITE);
    c.Text(106, 96, ActivityLabel(activity));
    c.Text(106, 126, activity == Activity::Recording ? "松开 BOOT 即可提交" : "完成后在日程中显示结果");
    c.Text(106, 152, activity == Activity::Recording ? "最长 30 秒" : "长按上可先返回");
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
    exit_ = Exit::None;
    Reload();
}

VoiceMemoRenderer::Exit VoiceMemoRenderer::TakeExit(int* date) {
    const Exit exit = exit_;
    exit_ = Exit::None;
    if (date) *date = exit_date_;
    return exit;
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
    const bool was_busy = state_.activity != Activity::Idle;
    const auto old_saved = state_.last_saved_memo;
    state_ = voice::GetMemoState();
    loaded_ = true;
    if (state_.activity == Activity::Recording || was_busy || !Selected()) {
        screen_ = Screen::List;
        selected_id_ = state_.memos.empty() ? 0 : state_.memos.front().id;
    }
    if (state_.last_saved_memo && state_.last_saved_memo != old_saved && !state_.added.empty())
        screen_ = Screen::Saved;
}

std::vector<VoiceMemoRenderer::Action> VoiceMemoRenderer::Actions() const {
    std::vector<Action> actions{Action::Retry};
    if (Selected() && !Selected()->transcript.empty()) actions.push_back(Action::Read);
    actions.push_back(Action::Delete);
    return actions;
}

const char* VoiceMemoRenderer::ActionLabel(Action action) {
    switch (action) {
        case Action::Retry: return "重试并加入日程";
        case Action::Read: return "查看转写全文";
        case Action::Delete: return "删除这条备忘";
    }
    return "";
}

void VoiceMemoRenderer::RunAction(Action action) {
    switch (action) {
        case Action::Retry: voice::RetryMemo(selected_id_); break;
        case Action::Read: screen_ = Screen::Transcript; text_page_ = 0; break;
        case Action::Delete: screen_ = Screen::Delete; confirm_ = false; break;
    }
}

bool VoiceMemoRenderer::HandleInput(const ButtonEvent& event) {
    const bool changed = Changed();
    if (changed) Reload();
    const auto key = event.type;
    const bool activate = key == ButtonEvent::kBootClick;
    const bool back = key == ButtonEvent::kUpLongPress;
    const int step = key == ButtonEvent::kUpClick ? -1 : key == ButtonEvent::kDownClick ? 1 : 0;
    // The release of BOOT ends a recording; nothing else applies meanwhile.
    if (state_.activity == Activity::Recording) return true;
    if (state_.activity != Activity::Idle) {
        // Transcription carries on in the background, and the planner shows
        // its outcome, so there is no need to wait here.
        if (back) exit_ = Exit::Back;
        return true;
    }
    if (changed) return true;
    if (screen_ == Screen::Saved) {
        if (activate) {
            exit_ = Exit::Planner;
            exit_date_ = state_.completed || state_.added.empty() ? 0 : state_.added.front().date;
        } else if (back) {
            exit_ = Exit::Back;
        } else if (step) {
            screen_ = Screen::List;
        }
        return true;
    }
    // One level up, and out of the page from its top level.
    if (back) {
        if (screen_ == Screen::List) exit_ = Exit::Back;
        else screen_ = screen_ == Screen::Actions ? Screen::List : Screen::Actions;
        return true;
    }
    if (screen_ == Screen::List) {
        const int count = static_cast<int>(state_.memos.size());
        if (step && count) {
            const auto* selected = Selected();
            const int current = selected ? static_cast<int>(selected - state_.memos.data()) : 0;
            selected_id_ = state_.memos[(current + step + count) % count].id;
        } else if (activate && selected_id_) {
            screen_ = Screen::Actions;
            action_index_ = 0;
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
            if (!confirm_) {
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
    // The memo being worked on joins the list for a few seconds; counting it
    // would spend a waveform on one digit and another to take it back.
    const size_t queued = state_.memos.size() -
        (state_.activity != Activity::Idle && std::any_of(state_.memos.begin(), state_.memos.end(),
            [this](const voice::Memo& memo) { return memo.id == state_.active_id; }) ? 1 : 0);
    const std::string pending = "待处理 " + std::to_string(queued) + " / 12";
    c.Right(390, 14, pending, YELLOW);
    DrawHeaderStatus(fb, w, h, 390 - MeasureTextWidth(pending.c_str(), &planner_pixel_16) - 14, 9, indicators_);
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
        if (state_.activity == Activity::Recording) Footer(c, {{"按住 BOOT", "说话"}, {"松开", "提交"}});
        else Footer(c, {{"长按上", "返回，稍后看结果"}, {"长按下", "菜单"}});
        return;
    }
    if (screen_ == Screen::Saved && !state_.added.empty()) {
        Band(c, state_.completed ? "已完成待办" : "已加入日程", std::to_string(state_.added.size()) + " 项");
        for (size_t i = 0; i < std::min<size_t>(4, state_.added.size()); ++i) {
            const int y = 79 + 47 * i;
            const auto& item = state_.added[i];
            c.Fill(8, y, 384, 43, i % 2 ? WHITE : YELLOW);
            c.Fill(8, y, 6, 43, RED);
            c.Text(22, y + 4, FirstLine(item.title, 360));
            c.Text(22, y + 24, (item.done ? "已勾选  " : "") + When(item));
        }
        Footer(c, {{"BOOT", "看日程"}, {"长按上", "返回"}, {"按住 BOOT", "再说"}});
        return;
    }
    if (screen_ == Screen::List || !memo) {
        Band(c, "语音收件箱", "最长 30 秒");
        c.Fill(8, 79, 384, 39, RED);
        c.Text(20, 91, "按住 BOOT 说话", WHITE);
        c.Right(381, 91, "松手提交", WHITE);
        if (state_.memos.empty()) {
            c.Text(16, 134, "说一个提醒时间，或一段日程的起止时间；");
            c.Text(16, 160, "也可以说“买菜做完了”，勾选今天的待办。");
            c.Text(16, 192, "没有待处理的语音。");
            show_notice("");
        } else {
            const int index = memo ? static_cast<int>(memo - state_.memos.data()) : 0;
            const int start = std::max(0, index - 2);
            for (int i = start; i < std::min<int>(start + 3, state_.memos.size()); ++i) {
                const auto& row = state_.memos[i];
                const bool text = !row.transcript.empty();
                Row(c, 124 + 35 * (i - start), 34, text ? FirstLine(row.transcript, 232) : Recorded(row),
                    text ? "已转写" : "待转写", i == index);
            }
            show_notice("选择暂存，可重试或删除。");
        }
        if (state_.memos.empty()) Footer(c, {{"按住 BOOT", "说话"}, {"长按上", "返回"}, {"长按下", "菜单"}});
        else Footer(c, {{"上下", "选择"}, {"BOOT", "打开"}, {"长按上", "返回"}, {"长按下", "菜单"}});
    } else if (screen_ == Screen::Actions) {
        const auto actions = Actions();
        action_index_ = std::clamp(action_index_, 0, int(actions.size()) - 1);
        Band(c, stamp + (memo->duration_ms ? "   " + Duration(*memo) : ""), std::to_string(action_index_ + 1) + " / " + std::to_string(actions.size()));
        const int start = std::max(0, action_index_ - 3);
        for (int i = start; i < std::min<int>(start + 4, actions.size()); ++i) {
            const auto action = actions[i];
            const bool online = action == Action::Retry;
            Row(c, 78 + (i - start) * 37, 36, ActionLabel(action), online ? "联网" : "", i == action_index_);
        }
        show_notice("时间不明确时可重新录制，或在网页手动添加。");
        Footer(c, {{"上下", "选择"}, {"BOOT", "执行"}, {"长按上", "返回"}});
    } else if (screen_ == Screen::Transcript) {
        const auto lines = Lines(memo->transcript, 374);
        const int pages = (int(lines.size()) + kLinesPerPage - 1) / kLinesPerPage;
        text_page_ = std::clamp(text_page_, 0, pages - 1);
        Band(c, "转写全文", std::to_string(text_page_ + 1) + " / " + std::to_string(pages));
        for (int i = text_page_ * kLinesPerPage; i < std::min<int>((text_page_ + 1) * kLinesPerPage, lines.size()); ++i)
            c.Text(12, 86 + (i % kLinesPerPage) * 25, lines[i]);
        Footer(c, {{"上下", "翻页"}, {"BOOT", "返回"}, {"长按上", "返回"}});
    } else {
        Band(c, "删除备忘", "不可撤销");
        c.Fill(9, 89, 5, 98, RED);
        c.Text(28, 96, stamp);
        c.Text(28, 130, "删除这条待处理的语音或文字？");
        if (!state_.notice.empty()) c.Text(18, 192, FirstLine(state_.notice, 366));
        Choice(c, confirm_, "删除暂存");
        Footer(c, {{"上下", "选择"}, {"BOOT", "确认"}, {"长按上", "返回"}});
    }
}

}  // namespace rawdraw
