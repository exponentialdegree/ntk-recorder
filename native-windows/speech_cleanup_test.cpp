#include "speech_cleanup.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace {
using Buffer = std::vector<std::int16_t>;
constexpr double twoPi = 6.2831853071795864769;

void require(bool ok, const char* description, int rate) {
    if (ok) return;
    std::fprintf(stderr, "%d Hz: %s failed\n", rate, description);
    std::exit(1);
}
Buffer tone(int rate, double hz, int amplitude, double seconds = 2) {
    Buffer signal(static_cast<std::size_t>(rate * seconds));
    for (std::size_t i = 0; i < signal.size(); ++i)
        signal[i] = static_cast<std::int16_t>(std::lround(amplitude * std::sin(twoPi * hz * i / rate)));
    return signal;
}
double rmsTail(const Buffer& pcm, std::size_t length) {
    double total = 0;
    for (std::size_t i = pcm.size() - length; i < pcm.size(); ++i)
        total += static_cast<double>(pcm[i]) * pcm[i];
    return std::sqrt(total / static_cast<double>(length));
}

void tests(int rate) {
    ntk::SpeechCleanup dsp;
    auto src = tone(rate, 420, 15000);
    auto output = src;
    dsp.reset(rate, false, false);
    dsp.process(nullptr, 32, true, true);
    dsp.process(output.data(), output.size(), false, false);
    require(output == src, "dry bypass bit equality", rate);

    for (const auto hz : {50, 100, 150, 180, 700, 2400}) {
        output = tone(rate, hz, 9500);
        const auto before = rmsTail(output, rate / 2);
        dsp.reset(rate, true, false);
        dsp.process(output.data(), output.size(), true, false);
        const auto ratio = rmsTail(output, rate / 2) / before;
        require(hz <= 150 ? ratio < 0.004 : ratio > 0.96 && ratio < 1.03,
                hz <= 150 ? "steady hum harmonic rejection" : "non-hum signal preservation", rate);
    }

    auto quiet = tone(rate, 630, 3400);
    auto loud = tone(rate, 630, 22200);
    auto noise = tone(rate, 630, 210);
    const auto softReference = rmsTail(quiet, rate / 2);
    const auto loudReference = rmsTail(loud, rate / 2);
    const auto noiseReference = rmsTail(noise, rate / 2);
    dsp.reset(rate, false, true);
    dsp.process(quiet.data(), quiet.size(), false, true);
    dsp.process(loud.data(), loud.size(), false, true);
    dsp.process(noise.data(), noise.size(), false, true);
    require(rmsTail(quiet, rate / 2) > softReference * 2, "lift quiet speech-range signal", rate);
    require(rmsTail(loud, rate / 2) < loudReference / 1.6, "reduce loud speech-range signal", rate);
    require(rmsTail(loud, rate / 2) / rmsTail(quiet, rate / 2) < 1.25, "closer loudness", rate);
    require(rmsTail(noise, rate / 2) <= noiseReference * 1.01, "no low-level makeup", rate);

    Buffer overload(rate, 32767);
    dsp.reset(rate, false, true);
    const auto speech = tone(rate, 640, 2100);
    output = speech;
    dsp.process(output.data(), output.size(), false, true);
    dsp.process(overload.data(), overload.size(), false, true);
    require(*std::max_element(overload.begin(), overload.end()) < 31459, "continuous peak ceiling", rate);

    auto chunked = src;
    output = src;
    dsp.reset(rate, true, true);
    dsp.process(output.data(), output.size(), true, true);
    dsp.reset(rate, true, true);
    for (std::size_t i = 0; i < chunked.size(); i += 137)
        dsp.process(chunked.data() + i, std::min<std::size_t>(137, chunked.size() - i), true, true);
    require(output == chunked, "reset and block-size invariance", rate);

    output = src;
    dsp.process(output.data(), output.size(), false, false);
    const auto ramp = static_cast<std::size_t>(rate / 50);
    require(std::equal(output.begin() + ramp, output.end(), src.begin() + ramp),
            "smooth disable settles to bit-exact bypass within 20 ms", rate);
}
} // namespace

int main() {
    tests(44100);
    tests(48000);
    std::puts("Speech Cleanup: hum rejection, voice-band preservation, bounded level control, quiet floor, peak safety and streaming invariance passed at 44.1 and 48 kHz.");
}
