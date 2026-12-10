// Opt-in Windows runtime fixture, not a cross-compile-only proof.
// Run from a fresh empty directory. Leaves fixtures for independent ffprobe/decode checks. Verify codec aac, profile LC, mono,
// correct rate, and successful decoding of each ~2s 440 Hz audio track.
// MSVC: cl /std:c++17 /W4 /EHsc /MT aac_export_test.cpp ole32.lib mfuuid.lib
#include "aac_export.hpp"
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
    static_assert(ntk::kDefaultAacKbps == 128);
    static_assert(ntk::isAacBitrate(96) && ntk::isAacBitrate(128) && ntk::isAacBitrate(160) &&
        ntk::isAacBitrate(192) && !ntk::isAacBitrate(320) && !ntk::isAacBitrate(32));
    if (exists(L"rejected.m4a") ||
        ntk::exportAac(L"missing.wav", L"rejected.aac").ok || exists(L"rejected.aac")) return 1;
    for (const auto rate : {44100u, 48000u}) {
        const auto base = std::to_wstring(rate);
        const auto wav = base + L".wav";
        const auto samples = fixture(rate);
        if (!createWave(wav.c_str(), rate, samples)) return 2;
        if (ntk::exportAac(wav, L"rejected.m4a", 7).ok || exists(L"rejected.m4a")) return 3;
        if (ntk::exportAac(L"missing.wav", L"rejected.m4a").ok || exists(L"rejected.m4a")) return 4;
        for (const auto kbps : ntk::kAacBitrates) {
            const auto out = base + L"-" + std::to_wstring(kbps) + L".m4a";
            const auto result = kbps == ntk::kDefaultAacKbps ? ntk::exportAac(wav, out)
                                                            : ntk::exportAac(wav, out, kbps);
            if (!result.ok) {
                std::wcerr << out << L": " << result.error << L'\n';
                return 5;
            }
            if (!ntk::aacdetail::verifyOutput(out.c_str()) ||
                ntk::exportAac(wav, out, kbps).ok ||
                !ntk::aacdetail::verifyOutput(out.c_str()) ||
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
