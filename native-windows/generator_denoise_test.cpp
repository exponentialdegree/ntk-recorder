#include "generator_denoise.hpp"

#include <cassert>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <vector>

namespace {
using Filter = ntk::GeneratorDenoise;
using Sample = std::int16_t;
constexpr double pi = 3.14159265358979323846;

std::vector<Sample> mixture(unsigned rate, bool voice, double noiseScale = 1) {
    std::vector<Sample> v(rate * 2u);
    for (std::size_t i = 0; i < v.size(); ++i) {
        const double t = static_cast<double>(i) / rate;
        double x = 0;
        for (int k = 0; k < 19; ++k)
            x += noiseScale * 175 * std::sin(2*pi*(1320 + 40*k)*t + 0.31*k*k);
        if (voice)
            x += 2400 * std::sin(2*pi*210*t) + 1700 * std::sin(2*pi*510*t)
                 + 1900 * std::sin(2*pi*940*t) + 740 * std::sin(2*pi*2850*t);
        v[i] = static_cast<Sample>(x);
    }
    return v;
}

double rms(const std::vector<Sample>& x, std::size_t first, std::size_t end) {
    double q = 0;
    for (std::size_t i = first; i < end; ++i) q += static_cast<double>(x[i]) * x[i];
    return std::sqrt(q / static_cast<double>(end - first));
}

double tone(const std::vector<Sample>& x, unsigned rate, double hz) {
    double re = 0, im = 0;
    for (std::size_t i = rate; i < x.size(); ++i) {
        const double a = 2*pi*hz*static_cast<double>(i)/rate;
        re += x[i] * std::cos(a);
        im += x[i] * std::sin(a);
    }
    return std::sqrt(re*re + im*im);
}

template <bool Aligned>
std::vector<Sample> render(Filter& f, const std::vector<Sample>& data, bool enabled, std::size_t block) {
    const auto lag = Filter::latencySamples();
    std::vector<Sample> x = data;
    x.resize(data.size() + lag);
    for (std::size_t at = 0; at < x.size();) {
        const auto run = (std::min)(x.size() - at, block);
        if constexpr (Aligned) f.processAligned(x.data() + at, run, enabled);
        else f.process(x.data() + at, run, enabled);
        at += run;
    }
    return x;
}

void regress(unsigned rate) {
    const auto lag = Filter::latencySamples();
    Filter f;
    f.reset(rate);
    const auto mixed = mixture(rate, true);
    const auto raw = render<false>(f, mixed, true, 173);
    assert(std::equal(mixed.begin(), mixed.end(), raw.begin())); // Untrained instant bypass.

    f.reset(rate);
    auto delayed = render<true>(f, mixed, true, 257);
    assert(std::all_of(delayed.begin(), delayed.begin() + lag, [](Sample p){return p == 0;}));
    assert(std::equal(mixed.begin(), mixed.end(), delayed.begin() + lag)); // Untrained always aligned.

    f.reset(rate);
    const auto noise = mixture(rate, false);
    f.startLearning();
    auto training = noise;
    f.processAligned(training.data(), training.size(), true);
    assert(f.trained() && !f.learning() && f.learnedFrames() == 64);
    const auto profile = f.snapshot();
    assert(profile.sampleRate == rate);

    auto invalid = profile;
    invalid.bins[32] = std::numeric_limits<float>::quiet_NaN();
    assert(!f.restore(invalid));
    invalid = profile;
    invalid.sampleRate = rate == 44100 ? 48000 : 44100;
    assert(!f.restore(invalid));
    assert(f.restore(profile) && f.trained());

    auto filteredNoise = render<true>(f, noise, true, 137);
    filteredNoise.erase(filteredNoise.begin(), filteredNoise.begin() + lag);
    assert(rms(filteredNoise, rate, noise.size()) < 0.24 * rms(noise, rate, noise.size()));

    auto louderNoise = mixture(rate, false, 2.0);
    assert(f.restore(profile));
    auto filteredLouder = render<true>(f, louderNoise, true, 211);
    filteredLouder.erase(filteredLouder.begin(), filteredLouder.begin() + lag);
    assert(rms(filteredLouder, rate, louderNoise.size()) < 0.5 * rms(louderNoise, rate, louderNoise.size()));

    assert(f.restore(profile));
    auto once = render<true>(f, mixed, true, mixed.size() + lag);
    assert(f.restore(profile));
    auto chunks = render<true>(f, mixed, true, 173);
    assert(once == chunks);
    once.erase(once.begin(), once.begin() + lag);
    assert(once.size() == mixed.size());
    for (const double hz : {210.0, 510.0, 940.0, 2850.0}) {
        const double ratio = tone(once, rate, hz) / tone(mixed, rate, hz);
        assert(ratio > 0.98 && ratio < 1.02);
    }
    assert(f.restore(profile));
    auto toggled = mixed;
    toggled.resize(mixed.size() + lag);
    const std::size_t change = rate;
    f.processAligned(toggled.data(), change, true);
    f.processAligned(toggled.data() + change, toggled.size() - change, false);
    assert(std::equal(toggled.begin() + change + lag, toggled.end(), mixed.begin() + change));

    f.reset(rate, true);
    assert(f.trained());
    f.startLearning();
    std::vector<Sample> invalidTraining(rate * 2u);
    f.processAligned(invalidTraining.data(), invalidTraining.size(), true);
    assert(f.trained() && !f.learning() && f.snapshot().bins == profile.bins);
    f.reset(rate == 44100 ? 48000 : 44100, true);
    assert(!f.trained() && !f.restore(profile));
}
}

int main() {
    regress(44100);
    regress(48000);
    std::cout << "Generator noise: exact dry delay/flush, profile safety, tonal attenuation, voice-band preservation, and block invariance passed.\n";
}
