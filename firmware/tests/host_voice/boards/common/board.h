#pragma once
#include "audio/audio_codec.h"
class Board {
public:
    static Board& GetInstance() { static Board board; return board; }
    AudioCodec* GetAudioCodec() { return &codec; }
    void FlashActivityLed() {}
    const char* GetUuid() { return "test"; }
private:
    AudioCodec codec;
};
