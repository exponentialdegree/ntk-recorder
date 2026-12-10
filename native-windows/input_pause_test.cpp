#include "input_pause.hpp"
#include <cassert>
#include <iostream>
#include <limits>

namespace {
using Gate = ntk::InputPauseGate;
using State = Gate::State;

void defaultContinuesAndMarks() {
    Gate gate;
    gate.reset(10);
    assert(gate.observeSignal(100, -85) == Gate::None);
    assert(gate.observeSignal(3100, -85) == Gate::SilenceBegan);
    assert(gate.sustainedSilence() && gate.quietSince() == 100 && gate.shouldWrite());
    assert(gate.tick(4599) == Gate::None);
    assert(gate.tick(4600) == (Gate::InputLost | Gate::SilenceEnded));
    assert(gate.inputMissing() && gate.missingSince() == 3100 && gate.shouldWrite());
    assert(gate.tick(10000) == Gate::None);
    assert(gate.observeSignal(10010, -35) == Gate::InputRestored);
    assert(!gate.inputMissing() && gate.shouldWrite());
}

void automaticAndManual() {
    Gate gate;
    Gate::Options options;
    options.pauseOnDisconnect = options.pauseOnSilence = true;
    options.silenceMs = 100;
    options.noInputMs = 250;
    gate.reset(0, options);
    gate.observeSignal(10, -60);
    gate.observeSignal(70, -42); // short silence never triggers
    gate.observeSignal(80, -65);
    assert(gate.observeSignal(180, -60) == (Gate::SilenceBegan | Gate::AutoPaused));
    assert(gate.state() == State::AutoSilence && !gate.shouldWrite());
    assert(gate.observeSignal(200, -56) == Gate::None); // hysteresis
    assert(gate.observeSignal(240, -54) == (Gate::SilenceEnded | Gate::AutoResumed));
    assert(gate.state() == State::Recording && gate.shouldWrite());

    assert(gate.inputLost(250) == (Gate::InputLost | Gate::AutoPaused));
    assert(gate.state() == State::AutoDisconnect && !gate.shouldWrite());
    assert(gate.observeSignal(260, -20) == Gate::None); // stale callback
    assert(gate.manualResume(270) == Gate::None); // must not override auto-pause
    gate.manualPause(280);
    assert(gate.state() == State::Manual && !gate.shouldWrite());
    gate.inputRestored(400);
    assert(gate.observeSignal(410, -20) == Gate::InputRestored);
    assert(gate.state() == State::Manual && !gate.shouldWrite());
    assert(gate.tick(10000) == Gate::None);
    gate.manualResume(11000);
    assert(gate.shouldWrite());
    assert(gate.tick(11249) == Gate::None);
    assert(gate.tick(11250) == (Gate::InputLost | Gate::AutoPaused));
    assert(gate.observeSignal(11300, -30) == (Gate::InputRestored | Gate::AutoResumed));
    assert(gate.shouldWrite());
}

void explicitOverride() {
    Gate gate;
    Gate::Options options;
    options.pauseOnDisconnect = options.pauseOnSilence = true;
    options.silenceMs = 10;
    gate.reset(0, options);
    gate.observeSignal(10, -80);
    assert(gate.observeSignal(20, -80) == (Gate::SilenceBegan | Gate::AutoPaused));
    gate.resumeOverride(25);
    assert(gate.sustainedSilence() && gate.mayWriteBuffer());
    assert(gate.observeSignal(30, -80) == Gate::None);
    assert(gate.observeSignal(40, -30) == Gate::SilenceEnded);
    gate.observeSignal(50, -80);
    assert(gate.observeSignal(60, -80) == (Gate::SilenceBegan | Gate::AutoPaused));
    gate.inputLost(70);
    gate.resumeOverride(75);
    assert(gate.inputMissing() && gate.shouldWrite() && !gate.mayWriteBuffer());
    assert(gate.observeSignal(80, -30) == Gate::None);
    gate.inputRestored(85);
    assert(gate.observeSignal(90, -30) == Gate::InputRestored);
    assert(gate.inputLost(100) == (Gate::InputLost | Gate::AutoPaused));
}

void reasonTransitionsAndDefensiveInputs() {
    Gate gate;
    Gate::Options options;
    options.pauseOnDisconnect = options.pauseOnSilence = true;
    options.silenceMs = 10;
    gate.reset(100, options);
    gate.observeSignal(101, -std::numeric_limits<double>::infinity());
    assert(gate.observeSignal(112, -80) == (Gate::SilenceBegan | Gate::AutoPaused));
    assert(gate.inputLost(113) == (Gate::InputLost | Gate::SilenceEnded));
    assert(gate.state() == State::AutoDisconnect);
    gate.inputRestored(151);
    assert(!gate.shouldWrite());
    assert(gate.observeSignal(150, -25) == (Gate::InputRestored | Gate::AutoResumed)); // monotonic clamp
    assert(gate.shouldWrite());
    assert(gate.manualPause(170) == Gate::None);
    assert(gate.inputLost(175) == Gate::InputLost);
    assert(gate.manualResume(180) == Gate::AutoPaused);
    assert(gate.state() == State::AutoDisconnect);
    gate.inputRestored(190);
    assert(gate.observeSignal(191, -40) == (Gate::InputRestored | Gate::AutoResumed));
}
}

int main() {
    defaultContinuesAndMarks();
    automaticAndManual();
    reasonTransitionsAndDefensiveInputs();
    explicitOverride();
    std::cout << "Input pause: default markers, heartbeat, silence hysteresis, sticky manual pause and explicit same-input recovery passed.\n";
}
