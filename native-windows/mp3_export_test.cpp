// Opt-in Windows runtime fixture, not a cross-compile-only proof.
// Run from a fresh empty directory. Leaves fixtures for independent ffprobe/decode checks.
// MSVC: cl /std:c++17 /W4 /EHsc /MT mp3_export_test.cpp ole32.lib
#include "mp3_export.hpp"
#include "wav_core.hpp"
#include <cmath>
#include <iostream>
#include <vector>

namespace {
using ntk::mp3detail::File;
bool exists(const wchar_t* path) { return GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES; }

std::vector<std::int16_t> fixture(unsigned rate) {
    std::vector<std::int16_t> pcm(rate * 2);
    for (unsigned i = 0; i < pcm.size(); ++i) {
        constexpr double tau = 6.283185307179586;
        pcm[i] = static_cast<std::int16_t>(10000 * std::sin(tau * 440 * i / rate));
    }
    return pcm;
}
bool createWave(const wchar_t* path, unsigned rate, const std::vector<std::int16_t>& pcm) {
    const File f(CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (f.h == INVALID_HANDLE_VALUE) return false;
    const auto bytes = static_cast<DWORD>(pcm.size() * sizeof(pcm[0]));
    const auto header = ntk::pcmHeader(rate, bytes);
    DWORD wrote = 0;
    return WriteFile(f.h, header.data(), static_cast<DWORD>(header.size()), &wrote, nullptr)
        && wrote == header.size() && WriteFile(f.h, pcm.data(), bytes, &wrote, nullptr) && wrote == bytes;
}
bool unchanged(const wchar_t* path, unsigned rate, const std::vector<std::int16_t>& pcm) {
    const File f(CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    const auto source = ntk::mp3detail::inspect(f);
    std::vector<std::int16_t> actual(pcm.size());
    return source.ok && source.rate == rate && source.bytes == pcm.size() * sizeof(pcm[0]) &&
        f.read(actual.data(), source.bytes) && actual == pcm;
}
}

int main() {
    static_assert(ntk::kDefaultMp3Kbps == 128);
    static_assert(ntk::isMp3Bitrate(96) && ntk::isMp3Bitrate(128) && ntk::isMp3Bitrate(192) &&
        ntk::isMp3Bitrate(256) && ntk::isMp3Bitrate(320) && !ntk::isMp3Bitrate(32));
    if (exists(L"rejected.mp3")) return 1;
    for (const auto rate : {44100u, 48000u}) {
        const auto base = std::to_wstring(rate);
        const auto wav = base + L".wav";
        const auto samples = fixture(rate);
        if (!createWave(wav.c_str(), rate, samples)) return 2;
        if (ntk::exportMp3(wav, L"rejected.mp3", 7).ok || exists(L"rejected.mp3")) return 3;
        if (ntk::exportMp3(L"missing.wav", L"rejected.mp3").ok || exists(L"rejected.mp3")) return 4;
        for (const auto kbps : ntk::kMp3Bitrates) {
            const auto out = base + L"-" + std::to_wstring(kbps) + L".mp3";
            const auto result = kbps == ntk::kDefaultMp3Kbps ? ntk::exportMp3(wav, out)
                                                            : ntk::exportMp3(wav, out, kbps);
            if (!result.ok) {
                std::wcerr << out << L": " << result.error << L'\n';
                return 5;
            }
            if (!ntk::mp3detail::verifyOutput(out.c_str(), kbps, rate) ||
                ntk::exportMp3(wav, out, kbps).ok ||
                !ntk::mp3detail::verifyOutput(out.c_str(), kbps, rate) ||
                !unchanged(wav.c_str(), rate, samples)) return 6;
            std::wcout << L"Pass: " << out << std::endl;
        }
    }
    const auto findName = WIN32_FIND_DATAW{};
    auto data = findName;
    HANDLE stray = FindFirstFileW(L"NTK*.tmp", &data);
    if (stray != INVALID_HANDLE_VALUE) {
        FindClose(stray);
        return 7;
    }
    return 0;
}
