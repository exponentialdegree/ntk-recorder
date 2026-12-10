#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>

namespace ntk {

// Streaming mono EQ for the headphone copy only. This shapes a mixed feed;
// it does not identify or separate vocals, people, or instruments.
class VoiceFirst {
public:
    VoiceFirst() noexcept { reset(48000.0, false); }

    void reset(double sampleRate, bool enabled = true) noexcept {
        rate_ = sampleRate == 44100.0 ? 44100.0 : 48000.0;
        wet_ = enabled ? 1.0 : 0.0;
        step_ = 1.0 / (0.020 * rate_);
        // Second-order Butterworth high pass (110 Hz) and a broad, gentle
        // 2.5 dB speech-presence bell. No gates, compression makeup or AGC.
        const double w = 2.0 * pi_ * 110.0 / rate_;
        const double c = std::cos(w), s = std::sin(w), a = s * 0.7071067811865476;
        highPass_.set((1 + c) / 2, -(1 + c), (1 + c) / 2,
                      1 + a, -2 * c, 1 - a);
        const double v = 2.0 * pi_ * 2400.0 / rate_;
        const double cv = std::cos(v), av = std::sin(v) / 1.7;
        const double gain = 1.1547819846894583; // 10^(2.5 / 40)
        presence_.set(1 + av * gain, -2 * cv, 1 - av * gain,
                      1 + av / gain, -2 * cv, 1 - av / gain);
    }

    void process(std::int16_t* samples, std::size_t frames, bool enabled) noexcept {
        if (!samples) return;
        for (std::size_t i = 0; i < frames; ++i) {
            const double dry = static_cast<double>(samples[i]) / 32768.0;
            const double shaped = softLimit(presence_.tick(highPass_.tick(dry)));
            if (enabled && wet_ < 1.0) {
                wet_ += step_;
                if (wet_ > 1.0) wet_ = 1.0;
            } else if (!enabled && wet_ > 0.0) {
                wet_ -= step_;
                if (wet_ < 0.0) wet_ = 0.0;
            }
            if (wet_ == 0.0) continue; // Exactly preserve a fully dry monitor.
            const double mixed = (dry + wet_ * (shaped - dry)) * 32768.0;
            if (mixed >= 32767.0) samples[i] = 32767;
            else if (mixed <= -32768.0) samples[i] = -32768;
            else samples[i] = static_cast<std::int16_t>(mixed + (mixed < 0 ? -0.5 : 0.5));
        }
    }

private:
    struct Biquad {
        double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
        void set(double x0, double x1, double x2, double y0, double y1, double y2) noexcept {
            b0 = x0 / y0; b1 = x1 / y0; b2 = x2 / y0;
            a1 = y1 / y0; a2 = y2 / y0;
            z1 = z2 = 0;
        }
        double tick(double x) noexcept {
            const double y = b0 * x + z1;
            z1 = b1 * x - a1 * y + z2;
            z2 = b2 * x - a2 * y;
            // Quiet tails must not turn into CPU-expensive subnormal values.
            if (std::abs(z1) < 1.e-20) z1 = 0;
            if (std::abs(z2) < 1.e-20) z2 = 0;
            return y;
        }
    };

    // Continuous slope at the knee; bounded by 0.96 of full scale.
    static double softLimit(double sample) noexcept {
        constexpr double knee = 0.73;
        constexpr double headroom = 0.23;
        const double magnitude = std::abs(sample);
        if (magnitude <= knee) return sample;
        const double over = magnitude - knee;
        const double limited = knee + headroom * over / (headroom + over);
        return sample < 0 ? -limited : limited;
    }

    static constexpr double pi_ = 3.14159265358979323846;
    Biquad highPass_, presence_;
    double rate_ = 48000, wet_ = 0, step_ = 1.0 / 960;
};

} // namespace ntk
