#pragma once

#include "common/voice_memos.h"
#include "page_renderer.h"
#include "planner_view.h"

namespace rawdraw {

class VoiceMemoRenderer : public PageRenderer {
public:
    void Init(int width, int height) override;
    void Render(uint8_t* fb, int width, int height) override;
    bool HandleInput(const ButtonEvent& event) override;
    PersistentDisplayDependencies GetPersistentDisplayDependencies() const override {
        return PersistentDependencyMask(PersistentDisplayDependency::Alerts);
    }
    bool Changed() const;
    void SetIndicators(const DeviceIndicators& indicators) { indicators_ = indicators; }

    // Where a key press asked to go. Back returns to the page the voice page
    // was opened from; Planner shows the planner at `date` (0 = today).
    enum class Exit { None, Back, Planner };
    Exit TakeExit(int* date);

private:
    enum class Screen { List, Actions, Transcript, Delete, Saved };
    enum class Action { Retry, Read, Delete };
    Screen screen_ = Screen::List;
    voice::MemoState state_{};
    uint32_t revision_ = 0;
    bool loaded_ = false;
    uint32_t selected_id_ = 0;
    int action_index_ = 0;
    int text_page_ = 0;
    bool confirm_ = false;
    DeviceIndicators indicators_;
    Exit exit_ = Exit::None;
    int exit_date_ = 0;

    void Reload();
    const voice::Memo* Selected() const;
    std::vector<Action> Actions() const;
    static const char* ActionLabel(Action action);
    void RunAction(Action action);
};

}  // namespace rawdraw
