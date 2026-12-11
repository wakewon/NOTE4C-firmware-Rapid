#pragma once

#include <cstdint>

// The portal's credential test, kept free of ESP-IDF so it can be tested on
// the host. The owner serialises every call under its own lock.
//
// Why it exists: the portal runs in APSTA mode, and when the station joins a
// router on another channel the hotspot follows it (IDF announces the switch
// with a CSA; phones that ignore it drop off and rejoin, and a captive-portal
// sheet closes with the network). A /submit that waited the whole connection
// out lost its reply that way, and the exit then relied on the success page
// posting /exit through the same switch: the credentials were saved, but the
// phone showed an error and the device stayed in the portal. The test now runs
// after /submit has answered, the page polls its result, and the device leaves
// the portal by itself once the credentials are saved.
namespace provisioning {

enum class Phase : uint8_t { Idle, Connecting, Connected, Failed };

// Why an attempt failed, as the page names it.
enum class Failure : uint8_t { None, Connect, Save, Stopped };

enum class Submit : uint8_t {
    Accepted,  // a new attempt; run it with the returned attempt number
    Busy,      // an attempt is still running
    Done,      // the credentials are already saved; the portal is closing
};

enum class ExitReason : uint8_t {
    Requested,  // POST /exit from the portal page: honoured in any phase
    DonePage,   // the success page was fetched: only after a saved attempt
    Fallback,   // the page never came back for its result
};

class Tracker {
public:
    // A new portal session: earlier attempts' results and exits no longer
    // apply. Attempt numbers keep counting so a page can tell a new attempt
    // from the one it saw before submitting.
    void Begin() {
        ++session_;
        phase_ = Phase::Idle;
        failure_ = Failure::None;
        exit_taken_ = false;
    }

    Submit Start(uint32_t* attempt) {
        if (phase_ == Phase::Connecting) return Submit::Busy;
        if (phase_ == Phase::Connected) return Submit::Done;
        phase_ = Phase::Connecting;
        failure_ = Failure::None;
        *attempt = ++attempt_;
        return Submit::Accepted;
    }

    // The worker's result. One that belongs to an earlier session or attempt
    // is dropped.
    bool Finish(uint32_t session, uint32_t attempt, Failure failure) {
        if (!Current(session, attempt) || phase_ != Phase::Connecting) return false;
        phase_ = failure == Failure::None ? Phase::Connected : Phase::Failed;
        failure_ = failure;
        return true;
    }

    // Whether to leave the portal now. True at most once per session, and a
    // late reason from an earlier session never closes a newer one.
    bool TakeExit(uint32_t session, ExitReason reason) {
        if (session != session_ || exit_taken_) return false;
        if (reason != ExitReason::Requested && phase_ != Phase::Connected) return false;
        exit_taken_ = true;
        return true;
    }

    bool Current(uint32_t session, uint32_t attempt) const {
        return session == session_ && attempt == attempt_;
    }
    bool Current(uint32_t session) const { return session == session_; }

    uint32_t session() const { return session_; }
    uint32_t attempt() const { return attempt_; }
    Phase phase() const { return phase_; }
    Failure failure() const { return failure_; }

private:
    uint32_t session_ = 0;
    uint32_t attempt_ = 0;
    Phase phase_ = Phase::Idle;
    Failure failure_ = Failure::None;
    bool exit_taken_ = false;
};

constexpr const char* PhaseName(Phase phase) {
    switch (phase) {
        case Phase::Connecting: return "connecting";
        case Phase::Connected: return "connected";
        case Phase::Failed: return "failed";
        case Phase::Idle: break;
    }
    return "idle";
}

constexpr const char* FailureName(Failure failure) {
    switch (failure) {
        case Failure::Connect: return "connect";
        case Failure::Save: return "save";
        case Failure::Stopped: return "stopped";
        case Failure::None: break;
    }
    return "";
}

}  // namespace provisioning
