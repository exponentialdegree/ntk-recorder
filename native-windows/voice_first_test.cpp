#include "voice_first.hpp"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <vector>

namespace {

constexpr double pi = 3.14159265358979323846;
using Sample = std::int16_t;

std::vector<Sample> tone(int rate, double hz, int amplitude) {
    std::vector<Sample> samples(static_cast<std::size_t>(rate));
    for (std::size_t i = 0; i < samples.size(); ++i)
        samples[i] = static_cast<Sample>(amplitude * std::sin(2 * pi * hz * static_cast<double>(i) / rate));
    return samples;
}

double energy(const std::vector<Sample>& v) {
    double sum = 0;
    // Ignore the filter startup transient.
    for (std::size_t i = v.size() / 2; i < v.size(); ++i)
        sum += static_cast<double>(v[i]) * v[i];
    return sum;
}

double response(int rate, double hz) {
    auto samples = tone(rate, hz, 6000);
    const double before = energy(samples);
    ntk::VoiceFirst effect;
    effect.reset(rate);
    effect.process(samples.data(), samples.size(), true);
    return 10 * std::log10(energy(samples) / before);
}

void testRate(int rate) {
    assert(response(rate, 30) < -19.0);
    assert(response(rate, 50) < -12.0);
    assert(response(rate, 400) > -0.4 && response(rate, 400) < 0.7);
    assert(response(rate, 2400) > 2.3 && response(rate, 2400) < 2.7);

    ntk::VoiceFirst effect;
    effect.reset(rate, false);
    auto actual = tone(rate, 2400, 9000);
    const auto input = actual;
    effect.process(actual.data(), actual.size(), false);
    assert(actual == input);

    auto dry = tone(rate, 2400, 9000);
    auto wet = dry;
    effect.reset(rate);
    effect.process(wet.data(), wet.size(), true);
    auto toggled = dry;
    effect.reset(rate, false);
    effect.process(toggled.data(), toggled.size(), true);
    assert(std::abs(toggled[2] - dry[2]) < 8);
    assert(std::equal(toggled.begin() + rate / 20, toggled.end(), wet.begin() + rate / 20));

    auto peak = tone(rate, 2400, 32767);
    effect.reset(rate);
    effect.process(peak.data(), peak.size(), true);
    for (const auto x : peak) assert(std::abs(static_cast<int>(x)) < 31458);

    // Reset must discard prior state and produce the same result across block sizes.
    effect.reset(rate);
    auto silent = std::vector<Sample>(5000);
    effect.process(silent.data(), silent.size(), true);
    assert(std::all_of(silent.begin(), silent.end(), [](Sample x) { return x == 0; }));
    effect.reset(rate);
    auto batched = dry;
    for (std::size_t i = 0; i < batched.size(); i += 173)
        effect.process(batched.data() + i, (std::min)(std::size_t{173}, batched.size() - i), true);
    assert(batched == wet);

    // Switching it off with the filter warmed up also returns to bit-exact dry.
    effect.process(dry.data(), dry.size(), false);
    assert(std::equal(dry.begin() + rate / 20, dry.end(), input.begin() + rate / 20));
}

} // namespace

int main() {
    testRate(44100);
    testRate(48000);
    std::cout << "Voice First: frequency response, headroom, bit-exact bypass, 20 ms toggle, reset and block invariance passed at 44.1 and 48 kHz.\n";
}
