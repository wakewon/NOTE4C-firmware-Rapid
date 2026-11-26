#pragma once

#include "page_renderer.h"
#include "planner_view.h"

namespace rawdraw {

class CalendarRenderer : public PageRenderer {
public:
    void Init(int width, int height) override;
    void Render(uint8_t* fb, int width, int height) override;
    bool HandleInput(const ButtonEvent& event) override;
    PersistentDisplayDependencies GetPersistentDisplayDependencies() const override;

    bool ReturnToToday();
    bool TasksChanged() const;
    void SetIndicators(const DeviceIndicators& indicators) { indicators_ = indicators; }
    // Shows `date` (0 or today = follow the clock, negative = stay where the
    // view is) with a one-line message in
    // place of the key hints until the next key press. Used when a voice
    // memo finishes: the planner is where its result is visible.
    void ShowResult(int date, const std::string& notice, bool is_error);
    bool HasResult() const { return !result_notice_.empty(); }
    // Takes the message down, and the view back to today if only the result
    // had moved it: both leave in the same waveform.
    void ClearResult();

private:
    PlannerView view_ = PlannerView::Day;
    // Zero follows the local clock, including midnight rollover.
    int browse_date_ = 0;
    uint32_t selected_id_ = 0;
    uint32_t revision_ = 0;
    bool loaded_ = false;
    bool read_failed_ = false;
    bool save_failed_ = false;
    std::vector<planner::Task> tasks_;
    DeviceIndicators indicators_;
    std::string result_notice_;
    bool result_is_error_ = false;
    bool result_moved_view_ = false;

    void LoadTasks();
};

}  // namespace rawdraw
