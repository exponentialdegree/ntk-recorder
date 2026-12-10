#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace ntk {

// Monitor signal health without replacing the selected endpoint. A confirmed
// hardware loss latches until the caller reopens that same endpoint; silence
// never changes endpoints. This class does not open or stop audio devices.
class InputPauseGate {
public:
    using Millis = std::uint64_t;

    struct Options {
        bool pauseOnDisconnect = false;
        bool pauseOnSilence = false;
        double silenceDbfs = -58.0;
        double resumeHysteresisDb = 4.0;
        Millis silenceMs = 3000;
        Millis noInputMs = 1500;
    };

    enum class State { Recording, Manual, AutoDisconnect, AutoSilence };
    enum Event : unsigned {
        None = 0,
        SilenceBegan = 1u << 0,
        SilenceEnded = 1u << 1,
        InputLost = 1u << 2,
        InputRestored = 1u << 3,
        AutoPaused = 1u << 4,
        AutoResumed = 1u << 5
    };
    using Events = unsigned;

    void reset(Millis now) noexcept { reset(now, Options{}); }
    void reset(Millis now, Options options) noexcept {
        options_ = options;
        options_.silenceDbfs = std::isfinite(options.silenceDbfs)
            ? std::clamp(options.silenceDbfs, -100.0, -10.0) : -58.0;
        options_.resumeHysteresisDb = std::isfinite(options.resumeHysteresisDb)
            ? std::clamp(options.resumeHysteresisDb, 0.0, 9.0) : 4.0;
        options_.silenceMs = (std::max)(options.silenceMs, Millis{1});
        options_.noInputMs = (std::max)(options.noInputMs, Millis{1});
        lastNow_ = lastSignal_ = quietStart_ = lostAt_ = now;
        quietCandidate_ = silence_ = missing_ = hardLost_ = manual_ = false;
        overrideMissing_ = overrideSilence_ = false;
    }

    State state() const noexcept {
        if (manual_) return State::Manual;
        if (missing_ && options_.pauseOnDisconnect && !overrideMissing_) return State::AutoDisconnect;
        if (silence_ && options_.pauseOnSilence && !overrideSilence_) return State::AutoSilence;
        return State::Recording;
    }

    bool shouldWrite() const noexcept { return state() == State::Recording; }
    bool mayWriteBuffer() const noexcept { return shouldWrite() && !hardLost_; }
    bool inputMissing() const noexcept { return missing_; }
    bool sustainedSilence() const noexcept { return silence_; }
    Millis missingSince() const noexcept { return lostAt_; }
    Millis quietSince() const noexcept { return quietStart_; }

    // Call only for non-empty blocks from the selected capture endpoint, using
    // unprocessed peak dBFS. A good block clears a heartbeat gap, but cannot
    // clear a driver failure by itself (stale callbacks must not resume a take).
    Events observeSignal(Millis now, double peakDbfs) noexcept {
        const State before = state();
        now = monotonic(now);
        if (hardLost_) return None;
        lastSignal_ = now;
        Events events = releaseMissing();
        if (!manual_) {
            const bool quiet = std::isnan(peakDbfs) || peakDbfs <= options_.silenceDbfs;
            if (silence_) {
                if (!std::isnan(peakDbfs) &&
                    peakDbfs >= options_.silenceDbfs + options_.resumeHysteresisDb &&
                    !quiet) {
                    silence_ = quietCandidate_ = overrideSilence_ = false;
                    events |= SilenceEnded;
                }
            } else if (!quiet) {
                quietCandidate_ = false;
            } else if (!quietCandidate_) {
                quietCandidate_ = true;
                quietStart_ = now;
            } else if (now - quietStart_ >= options_.silenceMs) {
                silence_ = true;
                events |= SilenceBegan;
            }
        }
        return transitions(before, events);
    }

    // Call periodically even when no capture callback arrives. No frames
    // is a heartbeat gap, not audio silence. Manual device stop suspends the
    // heartbeat detector, but cannot mask an explicit hardware-loss event.
    Events tick(Millis now) noexcept {
        const State before = state();
        now = monotonic(now);
        Events events = None;
        if (!manual_ && !missing_ && now - lastSignal_ >= options_.noInputMs)
            events = enterMissing(lastSignal_);
        return transitions(before, events);
    }

    Events inputLost(Millis now) noexcept {
        const State before = state();
        now = monotonic(now);
        hardLost_ = true;
        return transitions(before, enterMissing(now));
    }

    // Invoke only after the originally selected endpoint has restarted.
    // This merely arms recovery; a subsequent original-input block confirms it.
    void inputRestored(Millis now) noexcept {
        lastSignal_ = monotonic(now);
        hardLost_ = false;
    }

    Events manualPause(Millis now) noexcept {
        monotonic(now);
        if (manual_) return None;
        manual_ = true;
        return releaseSilence();
    }

    Events manualResume(Millis now) noexcept {
        if (!manual_) return None; // Never override an automatic reason.
        lastSignal_ = monotonic(now);
        manual_ = false;
        // Resume requested; if hardware is still missing, retain that condition.
        return state() == State::AutoDisconnect ? AutoPaused : None;
    }

    // Explicit override, distinct from a normal manual Resume. Keep this take
    // open through the current episode, and re-arm auto-pause after recovery.
    // It never clears a hard loss or enables writes from a stale endpoint.
    void resumeOverride(Millis now) noexcept {
        lastSignal_ = monotonic(now);
        manual_ = false;
        overrideMissing_ = missing_;
        overrideSilence_ = silence_;
        if (!silence_) quietCandidate_ = false;
    }

private:
    static bool automatic(State s) noexcept {
        return s == State::AutoDisconnect || s == State::AutoSilence;
    }

    Events transitions(State before, Events events) const noexcept {
        const State after = state();
        if (before == State::Recording && automatic(after)) events |= AutoPaused;
        if (automatic(before) && after == State::Recording) events |= AutoResumed;
        return events;
    }

    Millis monotonic(Millis now) noexcept {
        lastNow_ = (std::max)(now, lastNow_);
        return lastNow_;
    }

    Events releaseSilence() noexcept {
        const Events flags = silence_ ? SilenceEnded : None;
        silence_ = quietCandidate_ = overrideSilence_ = false;
        return flags;
    }

    Events enterMissing(Millis at) noexcept {
        if (missing_) return None;
        missing_ = true;
        lostAt_ = at;
        return InputLost | releaseSilence();
    }

    Events releaseMissing() noexcept {
        if (!missing_) return None;
        missing_ = overrideMissing_ = false;
        return InputRestored;
    }

    Options options_{};
    Millis lastNow_ = 0, lastSignal_ = 0, quietStart_ = 0, lostAt_ = 0;
    bool quietCandidate_ = false, silence_ = false, missing_ = false;
    bool hardLost_ = false, manual_ = false;
    bool overrideMissing_ = false, overrideSilence_ = false;
};

} // namespace ntk
