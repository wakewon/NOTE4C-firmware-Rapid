#pragma once

#include "common/voice_memos.h"
#include "page_renderer.h"

namespace rawdraw {

class VoiceMemoRenderer : public PageRenderer {
public:
    void Init(int width, int height) override;
    void Render(uint8_t* fb, int width, int height) override;
    bool HandleInput(const ButtonEvent& event) override;
    bool Changed() const;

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

    void Reload();
    const voice::Memo* Selected() const;
    std::vector<Action> Actions() const;
    static const char* ActionLabel(Action action);
    void RunAction(Action action);
};

}  // namespace rawdraw
