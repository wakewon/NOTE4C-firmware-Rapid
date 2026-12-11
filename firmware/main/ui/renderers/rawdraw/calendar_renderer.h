#pragma once

#include "page_renderer.h"
#include "planner_view.h"
#include <utility>

namespace rawdraw {

class CalendarRenderer : public PageRenderer {
public:
    void Init(int width, int height) override;
    void Render(uint8_t* fb, int width, int height) override;
    bool HandleInput(const ButtonEvent& event) override;
    PersistentDisplayDependencies GetPersistentDisplayDependencies() const override;

    // Back to today (长按上). Also ends the interaction.
    bool ReturnToToday(bool keep_checked_positions = false);
    // Leaves date browsing and the cursor, but stays on the date and view the
    // user chose: idle, sleep and the desktop menu only end the interaction.
    bool EndInteraction(bool keep_checked_positions = false);
    // 0 follows today. ShowDate() puts a retained position back after a wake.
    int BrowseDate() const { return browse_date_; }
    void ShowDate(int date);
    // Set by a change to most of the page -- another date, week, month or
    // view -- which the refresh takes over with a black/yellow preflash.
    bool TakePageChange() { return std::exchange(page_change_, false); }
    bool TasksChanged() const;
    bool BulletinChanged() const;
    int64_t BoardDeadline() const { return board_deadline_; }
    bool InteractionExpired() const;
    bool TakeCompletionRefresh() { return std::exchange(completion_refresh_, false); }
    bool Interacting() const { return interaction_until_us_ != 0; }
    bool BrowsingDates() const { return browsing_calendar_; }
    void SetIndicators(const DeviceIndicators& indicators) { indicators_ = indicators; }
    // Shows `date` (0 or today = follow the clock, negative = stay where the
    // view is) with a one-line notice until the next key press. Used when a voice
    // memo finishes: the planner is where its result is visible.
    void ShowResult(int date, const std::string& notice, bool is_error);
    bool HasResult() const { return !result_notice_.empty(); }
    // Takes the message down, and the view back to where it was if only the
    // result had moved it: both leave in the same waveform.
    void ClearResult();

private:
    PlannerView view_ = PlannerView::Day;
    // Zero follows the local clock, including midnight rollover.
    int browse_date_ = 0;
    bool browsing_calendar_ = false;
    int64_t interaction_until_us_ = 0;
    struct RowKey {
        uint32_t id = 0;
        planner::ItemKind kind = planner::ItemKind::Todo;
        bool linked = false;
        std::string event_key;
        bool Matches(const planner::Task& t) const;
    };
    struct HeldRow { RowKey key; int index; };
    RowKey selected_;
    int held_day_ = 0;
    std::vector<HeldRow> held_rows_;
    bool completion_refresh_ = false;
    int loaded_day_ = 0;
    uint32_t bulletin_revision_=0;
    int64_t board_deadline_=0, manual_board_until_=0;
    uint32_t almanac_revision_ = 0;
    uint32_t calendar_revision_ = 0;
    int calendar_offset_ = 0;
    bool calendar_failed_ = false;
    uint32_t revision_ = 0;
    bool loaded_ = false;
    bool read_failed_ = false;
    bool save_failed_ = false;
    std::vector<planner::Task> tasks_;
    DeviceIndicators indicators_;
    std::string result_notice_;
    bool result_is_error_ = false;
    bool result_moved_view_ = false;
    int result_return_date_ = 0;
    bool page_change_ = false;

    void LoadTasks();
    std::vector<const planner::Task*> DisplayedItems(int date, int today) const;
    int SelectedIndex(const std::vector<const planner::Task*>& items) const;
    void Select(const planner::Task& item);
};

}  // namespace rawdraw
