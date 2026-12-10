#pragma once
#include <array>
#include <cstdint>
#include <cwctype>
#include <string>
#include <string_view>

namespace ntk {
constexpr uint32_t MaxPcmBytes = 3500000000u;
using WaveHeader = std::array<uint8_t, 44>;
constexpr unsigned ChunkSamples = 1920; // 40 ms at 48 kHz.
constexpr unsigned MonitorBufferCount = 3;
constexpr unsigned RecordingGainMax = 200;
struct RecordedSample { int16_t value; bool clipping; };
constexpr RecordedSample recordingSample(int16_t input, unsigned percent) {
    const auto gain = static_cast<int32_t>(percent > RecordingGainMax ? RecordingGainMax : percent);
    const auto scaled = static_cast<int32_t>(input) * gain / 100;
    const auto bounded = scaled > 32767 ? 32767 : scaled < -32768 ? -32768 : scaled;
    return {static_cast<int16_t>(bounded), scaled > 32767 || scaled < -32768 || input == 32767 || input == -32768};
}
// Monitor gain adjusts a separate copy of the post-recording-gain samples.
constexpr int16_t monitorSample(int16_t sample, unsigned percent) {
    return static_cast<int16_t>(static_cast<int32_t>(sample) * static_cast<int32_t>(percent > 100 ? 100 : percent) / 100);
}

inline void field16(WaveHeader& h, unsigned n, uint16_t v) {
    for (unsigned i = 0; i < 2; ++i) h[n + i] = static_cast<uint8_t>(v >> (8u * i));
}
inline void field32(WaveHeader& h, unsigned n, uint32_t v) {
    for (unsigned i = 0; i < 4; ++i) h[n + i] = static_cast<uint8_t>(v >> (8u * i));
}
inline WaveHeader pcmHeader(uint32_t hz, uint32_t data) {
    WaveHeader h{};
    auto magic = [&h](unsigned at, const char* name) {
        for (unsigned i = 0; i < 4; ++i) h[at + i] = static_cast<uint8_t>(name[i]);
    };
    magic(0, "RIFF"); field32(h, 4, 36u + data); magic(8, "WAVE");
    magic(12, "fmt "); field32(h, 16, 16); field16(h, 20, 1);
    field16(h, 22, 1); field32(h, 24, hz); field32(h, 28, hz * 2u);
    field16(h, 32, 2); field16(h, 34, 16); magic(36, "data"); field32(h, 40, data);
    return h;
}
inline bool asciiName(wchar_t c) {
    return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z')
        || (c >= L'0' && c <= L'9') || c == L'-' || c == L'_';
}
inline std::wstring takePrefix(std::wstring_view input) {
    // The native Take name field preserves the preview's 64-character on-disk format.
    std::wstring result;
    for (wchar_t c : input) {
        if (result.size() >= 64) break;
        if (asciiName(c)) {
            if (!result.empty() || (c != L'-' && c != L'_')) result.push_back(c);
        } else if (!result.empty() && result.back() != L'-') result.push_back(L'-');
    }
    while (!result.empty() && (result.back() == L'-' || result.back() == L'_')) result.pop_back();
    auto upper = result;
    for (auto& c : upper) if (c >= L'a' && c <= L'z') c -= L'a' - L'A';
    const bool device = upper == L"CON" || upper == L"AUX" || upper == L"NUL" || upper == L"PRN"
        || (upper.size() == 4 && (upper.substr(0, 3) == L"COM" || upper.substr(0, 3) == L"LPT")
            && upper[3] >= L'1' && upper[3] <= L'9');
    return result.empty() || device ? L"Voice-take" : result;
}
}
