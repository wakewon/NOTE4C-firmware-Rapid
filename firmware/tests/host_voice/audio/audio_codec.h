#pragma once
#include <cstdint>
constexpr int AUDIO_CODEC_DMA_DESC_NUM = 6, AUDIO_CODEC_DMA_FRAME_NUM = 240;
class AudioCodec {
public:
    bool input_enabled() const { return enabled; }
    bool output_enabled() const { return false; }
    void EnableInput(bool on) { enabled = on; frames = 0; }
    bool ReadPcm(int16_t* data, int count);
    int amplitude = 2000;
private:
    bool enabled = false;
    int frames = 0;
};
