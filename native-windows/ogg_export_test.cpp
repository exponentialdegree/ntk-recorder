// Run this Windows fixture executable in an empty folder, with NTK_OGG_USE_VORBIS.
// The six retained outputs can be inspected with an independent Ogg Vorbis decoder.
#include "ogg_export.hpp"
#include "wav_core.hpp"
#include <cmath>
#include <iostream>
#include <vector>

namespace {
using ntk::mp3detail::File;
bool exists(const wchar_t* path) { return GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES; }

std::vector<std::int16_t> tone(unsigned rate) {
    std::vector<std::int16_t> pcm(rate * 2);
    constexpr double tau = 6.283185307179586;
    for (unsigned i = 0; i < pcm.size(); ++i) {
        const double time = static_cast<double>(i) / rate;
        const double ramp = (std::min)(1.0, time*100.0);
        pcm[i] = static_cast<std::int16_t>(ramp * (8500 * std::sin(tau*440*time) + 2500 * std::sin(tau*880*time)));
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
    using namespace ntk;
    static_assert(kDefaultOggQuality == OggQuality::Standard);
    static_assert(oggQualityFactor(OggQuality::Compact) < oggQualityFactor(kDefaultOggQuality));
    static_assert(oggQualityFactor(kDefaultOggQuality) < oggQualityFactor(OggQuality::High));
    if (exists(L"rejected.ogg")) return 1;
    for (const auto rate : {44100u, 48000u}) {
        const auto base = std::to_wstring(rate);
        const auto wav = base + L"-vorbis.wav";
        const auto samples = tone(rate);
        if (!createWave(wav.c_str(), rate, samples)) return 2;
        if (exportOgg(wav, L"rejected.ogg", static_cast<OggQuality>(33)).ok || exists(L"rejected.ogg")) return 3;
        if (exportOgg(L"missing.wav", L"rejected.ogg").ok || exists(L"rejected.ogg")) return 4;
        const auto empty = base + L"-empty.wav";
        if (!createWave(empty.c_str(), rate, {}) || exportOgg(empty, L"rejected.ogg").ok ||
            exists(L"rejected.ogg")) return 5;
        for (const auto item : {OggQuality::Compact, OggQuality::Standard, OggQuality::High}) {
            const wchar_t* label = item == OggQuality::Compact ? L"compact" :
                                   item == OggQuality::Standard ? L"standard" : L"high";
            const auto out = base + L"-" + label + L".ogg";
            const auto result = item == kDefaultOggQuality ? exportOgg(wav, out) : exportOgg(wav, out, item);
            if (!result.ok) {
                std::wcerr << out << L": " << result.error << L'\n';
                return 6;
            }
            if (!oggdetail::verifyHeader(out.c_str(), rate) || exportOgg(wav, out, item).ok ||
                !oggdetail::verifyHeader(out.c_str(), rate) || !unchanged(wav.c_str(), rate, samples)) return 7;
            std::wcout << L"Pass: " << out << std::endl;
        }
    }
    WIN32_FIND_DATAW data{};
    const HANDLE stray = FindFirstFileW(L"NTK*.tmp", &data);
    if (stray != INVALID_HANDLE_VALUE) {
        FindClose(stray);
        return 8;
    }
    return 0;
}
