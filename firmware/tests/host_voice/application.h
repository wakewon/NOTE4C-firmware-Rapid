#pragma once
class Application {
public:
    static Application& GetInstance() { static Application app; return app; }
    enum class VoiceConnection { Ready };
    VoiceConnection WaitForVoiceConnection(bool, int) { return VoiceConnection::Ready; }
    void RequestVoiceConnection() {}
    void NoticeVoiceNetworkWork() {}
    void PowerDownUnusedAudio() {}
    void Schedule(void (*fn)()) { fn(); }
};
