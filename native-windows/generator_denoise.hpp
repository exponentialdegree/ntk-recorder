#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace ntk {

// Learned, time-aligned frequency-domain attenuation for a COPY of a mixed
// feed. The caller must keep writing the original PCM independently.
class GeneratorDenoise {
public:
    static constexpr std::size_t FFTSize = 4096;
    static constexpr std::size_t HopSize = 1024;
    static constexpr std::size_t BinCount = FFTSize / 2 + 1;
    struct Profile {
        std::array<float, BinCount> bins{};
        unsigned sampleRate{};
    };

    GeneratorDenoise() noexcept {
        constexpr double pi = 3.14159265358979323846;
        for (std::size_t i = 0; i < FFTSize; ++i) {
            window_[i] = static_cast<float>(0.5 - 0.5 * std::cos(2 * pi * static_cast<double>(i) / FFTSize));
            std::size_t a = i, reversed = 0;
            for (std::size_t j = FFTSize; j > 1; j >>= 1) {
                reversed = (reversed << 1) | (a & 1u);
                a >>= 1;
            }
            bitReverse_[i] = static_cast<std::uint16_t>(reversed);
        }
        for (std::size_t i = 0; i < FFTSize / 2; ++i) {
            const double angle = 2 * pi * static_cast<double>(i) / FFTSize;
            cosine_[i] = static_cast<float>(std::cos(angle));
            sine_[i] = static_cast<float>(std::sin(angle));
        }
        reset();
    }

    static constexpr std::size_t latencySamples() noexcept { return FFTSize; }

    void reset(unsigned sampleRate = 48000, bool preserveProfile = false) noexcept {
        if (!preserveProfile || sampleRate != profile_.sampleRate) {
            profile_ = Profile{};
            anchorCount_ = 0;
        }
        sampleRate_ = sampleRate;
        clearHistory();
    }

    Profile snapshot() const noexcept { return profile_; }

    // A profile can never be applied at a different sample rate. On success,
    // input history restarts, and enabled output starts with exactly N zeros.
    bool restore(const Profile& in) noexcept {
        if (in.sampleRate == 0 || in.sampleRate != sampleRate_ || !validPower(in)) return false;
        profile_ = in;
        chooseAnchors();
        clearHistory();
        return true;
    }

    bool trained() const noexcept { return profile_.sampleRate != 0; }
    bool learning() const noexcept { return learning_; }
    unsigned learnedFrames() const noexcept { return learnedFrames_; }

    // Explicitly learn on noise alone. Dry audio continues while learning,
    // and an unusable capture preserves the last good profile.
    void startLearning() noexcept {
        learningPower_.fill(0);
        learnedFrames_ = 0;
        learnAt_ = clock_;
        learning_ = true;
    }

    void cancelLearning() noexcept { learning_ = false; }

    // Enabled + restored starts with exact constant latency including leading
    // zeros. For an aligned offline render, append latencySamples() zeros,
    // discard the first latencySamples() samples and retain input length.
    // Disabled or untrained is bit-exact dry and carries zero latency.
    // Do not toggle between those timing modes in a file being written.
    void process(std::int16_t* samples, std::size_t count, bool enabled) noexcept {
        processImpl(samples, count, enabled, false);
    }

    // For a continuously recorded processed copy. The delay is exactly N
    // whether disabled, untrained, training, toggled, or fully wet. The first
    // N samples are zero. Flush N zero input samples, then trim N output
    // samples at the start to preserve the original take length.
    void processAligned(std::int16_t* samples, std::size_t count, bool enabled) noexcept {
        processImpl(samples, count, enabled, true);
    }

private:
    void processImpl(std::int16_t* samples, std::size_t count, bool enabled, bool aligned) noexcept {
        if (!samples) return;
        const float mixStep = sampleRate_ == 44100 ? 1.0f / 882.0f : 1.0f / 960.0f;
        for (std::size_t i = 0; i < count; ++i) {
            const std::size_t ring = static_cast<std::size_t>(clock_ & RingMask);
            const float dryDelayed = input_[ring];
            input_[ring] = static_cast<float>(samples[i]) * (1.0f / 32768.0f);
            const float output = overlap_[ring];
            overlap_[ring] = 0;
            const bool ready = trained() && !learning_ && clock_ >= activeAt_;
            if (aligned) {
                wetMix_ = std::clamp(wetMix_ + (enabled && ready ? mixStep : -mixStep), 0.0f, 1.0f);
                samples[i] = pcm(dryDelayed + wetMix_ * (output - dryDelayed));
            } else if (enabled && ready) {
                samples[i] = pcm(output);
            }
            ++clock_;
            if (!(clock_ & (HopSize - 1)) && (trained() || learning_)) runFrame();
        }
    }

    static constexpr std::size_t RingMask = FFTSize - 1;
    static constexpr unsigned LearningFrames = 64;
    static constexpr std::size_t MaxAnchors = 128;
    static constexpr float PowerFloor = 1.0e-12f;

    static bool validPower(const Profile& in) noexcept {
        double total = 0;
        for (const float p : in.bins) {
            if (!std::isfinite(p) || p < 0 || p > 16'777'216.0f) return false;
            total += p;
        }
        return total > 1.0e-6;
    }

    static std::int16_t pcm(float sample) noexcept {
        const float scaled = sample * 32768.0f;
        if (scaled >= 32767.0f) return 32767;
        if (scaled <= -32768.0f) return -32768;
        return static_cast<std::int16_t>(scaled + (scaled < 0 ? -0.5f : 0.5f));
    }

    void clearHistory() noexcept {
        input_.fill(0);
        overlap_.fill(0);
        gain_.fill(1);
        clock_ = activeAt_ = learnAt_ = 0;
        learnedFrames_ = 0;
        learning_ = gainInitialized_ = false;
        scale_ = 1;
        wetMix_ = 0;
    }

    // Pick strong, non-adjacent tonal regions. Changes in their shared level
    // can track a louder/softer machine without continuously relearning speech.
    void chooseAnchors() noexcept {
        anchorCount_ = 0;
        float maximum = 0;
        for (std::size_t k = 2; k + 2 < BinCount; ++k)
            maximum = (std::max)(maximum, profile_.bins[k]);
        for (std::size_t k = 2; k + 2 < BinCount && anchorCount_ < MaxAnchors; ++k) {
            const double hz = static_cast<double>(k) * profile_.sampleRate / FFTSize;
            const float p = profile_.bins[k];
            if (hz < 70 || hz > 8000 || p < (std::max)(maximum * 0.003f, 1.e-7f)) continue;
            if (p >= profile_.bins[k - 1] && p > profile_.bins[k + 1]) {
                anchors_[anchorCount_++] = static_cast<std::uint16_t>(k);
                ++k;
            }
        }
    }

    void fft(bool inverse) noexcept {
        for (std::size_t i = 0; i < FFTSize; ++i) {
            const std::size_t j = bitReverse_[i];
            if (j > i) {
                std::swap(real_[i], real_[j]);
                std::swap(imag_[i], imag_[j]);
            }
        }
        for (std::size_t span = 2; span <= FFTSize; span <<= 1) {
            const std::size_t half = span >> 1, stride = FFTSize / span;
            for (std::size_t start = 0; start < FFTSize; start += span) {
                for (std::size_t i = 0; i < half; ++i) {
                    const std::size_t a = start + i, b = a + half, w = i * stride;
                    const float s = inverse ? sine_[w] : -sine_[w], c = cosine_[w];
                    const float r = real_[b] * c - imag_[b] * s;
                    const float j = real_[b] * s + imag_[b] * c;
                    real_[b] = real_[a] - r;
                    imag_[b] = imag_[a] - j;
                    real_[a] += r;
                    imag_[a] += j;
                }
            }
        }
    }

    void learnFrame() noexcept {
        if (clock_ - learnAt_ < FFTSize) return;
        for (std::size_t k = 0; k < BinCount; ++k) learningPower_[k] += power_[k];
        if (++learnedFrames_ < LearningFrames) return;
        Profile candidate;
        candidate.sampleRate = sampleRate_;
        for (std::size_t k = 0; k < BinCount; ++k)
            candidate.bins[k] = learningPower_[k] / static_cast<float>(LearningFrames);
        learning_ = false;
        if (candidate.sampleRate && validPower(candidate)) {
            profile_ = candidate;
            chooseAnchors();
            // Do not sample overlap built from the previous profile.
            activeAt_ = clock_ + FFTSize;
            gainInitialized_ = false;
            scale_ = 1;
        }
    }

    void updateScale() noexcept {
        if (anchorCount_ < 5) { scale_ = 1; return; }
        for (std::size_t n = 0; n < anchorCount_; ++n) {
            const std::size_t k = anchors_[n];
            const float p = power_[k - 1] + power_[k] + power_[k + 1];
            const float b = profile_.bins[k - 1] + profile_.bins[k] + profile_.bins[k + 1];
            ratios_[n] = p / (b + PowerFloor);
        }
        // Low quantile rejects speech present in only some anchors.
        auto offset = static_cast<std::ptrdiff_t>(anchorCount_ * 2 / 5);
        auto end = static_cast<std::ptrdiff_t>(anchorCount_);
        std::nth_element(ratios_.begin(), ratios_.begin() + offset, ratios_.begin() + end);
        const float desired = std::clamp(ratios_[static_cast<std::size_t>(offset)], 0.53f, 16.0f);
        scale_ += (desired - scale_) * (desired > scale_ ? 0.10f : 0.20f);
    }

    void runFrame() noexcept {
        const std::size_t start = static_cast<std::size_t>(clock_ & RingMask);
        for (std::size_t i = 0; i < FFTSize; ++i) {
            real_[i] = input_[(start + i) & RingMask] * window_[i];
            imag_[i] = 0;
        }
        fft(false);
        for (std::size_t k = 0; k < BinCount; ++k)
            power_[k] = real_[k] * real_[k] + imag_[k] * imag_[k];
        if (learning_) learnFrame();
        if (!trained()) return;
        updateScale();
        for (std::size_t k = 0; k < BinCount; ++k) {
            const float p = (std::max)(power_[k], PowerFloor);
            const float desired = std::sqrt((std::max)(0.004f, 1 - 1.65f * profile_.bins[k] * scale_ / p));
            const float a = desired > gain_[k] ? 0.87f : 0.64f;
            gain_[k] = gainInitialized_ ? gain_[k] + a * (desired - gain_[k]) : desired;
            real_[k] *= gain_[k];
            imag_[k] *= gain_[k];
            if (k && k < FFTSize / 2) {
                real_[FFTSize - k] = real_[k];
                imag_[FFTSize - k] = -imag_[k];
            }
        }
        gainInitialized_ = true;
        fft(true);
        // Four periodic Hann frames overlap; sum(Hann^2) = 1.5.
        constexpr float scale = (2.0f / 3.0f) / FFTSize;
        for (std::size_t i = 0; i < FFTSize; ++i)
            overlap_[(start + i) & RingMask] += real_[i] * (scale * window_[i]);
    }

    std::array<float, FFTSize> window_{}, input_{}, overlap_{}, real_{}, imag_{};
    std::array<float, FFTSize / 2> cosine_{}, sine_{};
    std::array<std::uint16_t, FFTSize> bitReverse_{};
    std::array<float, BinCount> power_{}, gain_{}, learningPower_{};
    std::array<std::uint16_t, MaxAnchors> anchors_{};
    std::array<float, MaxAnchors> ratios_{};
    std::size_t anchorCount_ = 0;
    Profile profile_{};
    unsigned sampleRate_ = 48000, learnedFrames_ = 0;
    std::uint64_t clock_ = 0, activeAt_ = 0, learnAt_ = 0;
    bool learning_ = false, gainInitialized_ = false;
    float scale_ = 1, wetMix_ = 0;
};

} // namespace ntk
