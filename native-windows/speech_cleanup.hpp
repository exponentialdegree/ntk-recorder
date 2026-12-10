#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace ntk {

// Mixed-input cleanup for monitoring or a separate processed copy only.
// Neither stage identifies speech, instruments or arbitrary background noise.
class SpeechCleanup {
public:
    SpeechCleanup() noexcept { reset(48000, false, false); }

    void reset(double rate, bool hum, bool level) noexcept {
        rate = rate == 44100.0 ? 44100.0 : 48000.0;
        // Narrow rejection of steady 50 Hz hum and its two lowest harmonics.
        // Higher frequencies and nonstationary engine noise are not removed.
        hum_[0].notch(50, 8, rate);
        hum_[1].notch(100, 12, rate);
        hum_[2].notch(150, 15, rate);
        humWet_ = hum ? 1.0 : 0.0;
        levelWet_ = level ? 1.0 : 0.0;
        step_ = 1.0 / (0.020 * rate);
        release_ = std::exp(-1.0 / (0.180 * rate));
        down_ = 1.0 - std::exp(-1.0 / (0.045 * rate));
        up_ = 1.0 - std::exp(-1.0 / (0.340 * rate));
        floorReturn_ = 1.0 - std::exp(-1.0 / (0.075 * rate));
        envelope_ = 0.0;
        gain_ = 1.0;
    }

    void process(std::int16_t* samples, std::size_t frames,
                 bool hum, bool level) noexcept {
        if (!samples) return;
        for (std::size_t i = 0; i < frames; ++i) {
            humWet_ = shift(humWet_, hum, step_);
            levelWet_ = shift(levelWet_, level, step_);

            const double dry = static_cast<double>(samples[i]) / 32768.0;
            const double filtered = hum_[2].tick(hum_[1].tick(hum_[0].tick(dry)));
            const double signal = dry + humWet_ * (filtered - dry);
            const double peak = std::abs(signal);
            envelope_ = std::max(peak, envelope_ * release_);
            if (envelope_ < 1e-15) envelope_ = 0;

            // No makeup below ~-36.5 dBFS, with a smooth transition to
            // full makeup near -28 dBFS. This is not a speech detector.
            constexpr double floor = 0.015;
            constexpr double open = 0.040;
            constexpr double target = 0.30;
            double desired = 1.0;
            if (envelope_ > floor) {
                desired = std::clamp(target / envelope_, 0.30, 2.65);
                if (desired > 1.0) {
                    const double weight = std::clamp((envelope_ - floor) / (open - floor), 0.0, 1.0);
                    desired = 1.0 + (desired - 1.0) * weight * weight * (3.0 - 2.0 * weight);
                }
            }
            const double smoothing = desired < gain_ ? down_ :
                envelope_ <= floor ? floorReturn_ : up_;
            gain_ += smoothing * (desired - gain_);
            const double leveled = softLimit(signal * gain_);
            if (humWet_ == 0.0 && levelWet_ == 0.0) continue;
            const double result = signal + levelWet_ * (leveled - signal);
            const double pcm = std::clamp(result * 32768.0, -32768.0, 32767.0);
            samples[i] = static_cast<std::int16_t>(std::lround(pcm));
        }
    }

private:
    static double shift(double value, bool enabled, double step) noexcept {
        // Snap on the final sample to avoid accumulating FP rounding tails.
        if (enabled) return value >= 1.0 - step * 1.00001 ? 1.0 : value + step;
        return value <= step * 1.00001 ? 0.0 : value - step;
    }

    struct Biquad {
        double b0 = 1, b1 = 0, a2 = 0, z1 = 0, z2 = 0;

        void notch(double hz, double q, double rate) noexcept {
            const double w = 6.2831853071795864769 * hz / rate;
            const double a = std::sin(w) / (2.0 * q);
            b0 = 1.0 / (1.0 + a);
            b1 = -2.0 * std::cos(w) * b0; // a1 == b1
            a2 = (1.0 - a) * b0;
            z1 = z2 = 0;
        }

        double tick(double input) noexcept {
            const double output = b0 * input + z1;
            z1 = b1 * (input - output) + z2;
            z2 = b0 * input - a2 * output;
            if (std::abs(z1) < 1.e-20) z1 = 0;
            if (std::abs(z2) < 1.e-20) z2 = 0;
            return output;
        }
    };

    static double softLimit(double x) noexcept {
        constexpr double knee = 0.74, room = 0.22;
        const double mag = std::abs(x);
        if (mag <= knee) return x;
        const double excess = mag - knee;
        return std::copysign(knee + room * excess / (room + excess), x);
    }

    Biquad hum_[3];
    double humWet_ = 0, levelWet_ = 0, step_ = 0;
    double envelope_ = 0, gain_ = 1;
    double release_ = 0, down_ = 0, up_ = 0, floorReturn_ = 0;
};

} // namespace ntk
