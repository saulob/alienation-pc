#pragma once

#include <functional>

namespace aln {

enum class PlayRequest { kStarting, kBusy, kFilesNotReady, kSaveFailed };

// PLAY's gate. An accepted request saves the settings once; a failed save keeps the launcher open and nothing starts.
class PlayGate {
public:
    PlayRequest Request(bool busy, bool files_ready, const std::function<bool()>& save) {
        if (starting_ || busy) {
            return PlayRequest::kBusy;
        }
        if (!files_ready) {
            return PlayRequest::kFilesNotReady;
        }
        if (!save()) {
            return PlayRequest::kSaveFailed;
        }
        starting_ = true;
        return PlayRequest::kStarting;
    }

    bool starting() const { return starting_; }
    // The game could not be started: the launcher stays open and PLAY can be pressed again.
    void Cancel() { starting_ = false; }

private:
    bool starting_ = false;
};

// How long the "starting" message stays on screen. The time runs from the first frame after one that drew the message,
// so the slow frame that accepted PLAY (file re-check, settings write) never uses it up unseen.
class PlayFeedback {
public:
    explicit PlayFeedback(double seconds) : seconds_(seconds) {}

    void Reset() {
        drawn_ = false;
        since_ = -1.0;
    }
    void MessageDrawn() { drawn_ = true; }
    bool Elapsed(double now) {
        if (!drawn_) {
            return false;
        }
        if (since_ < 0.0) {
            since_ = now;
        }
        return now - since_ >= seconds_;
    }

private:
    double seconds_;
    bool drawn_ = false;
    double since_ = -1.0;
};

} // namespace aln
