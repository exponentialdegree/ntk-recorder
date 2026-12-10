#pragma once
#include "mp3_export.hpp" // Canonical Recorder WAV and Windows destination helpers.
#ifdef NTK_OGG_USE_VORBIS
#include <vorbis/vorbisenc.h>
#endif

namespace ntk {
enum class OggQuality { Compact, Standard, High };
inline constexpr OggQuality kDefaultOggQuality = OggQuality::Standard;
constexpr float oggQualityFactor(OggQuality quality) {
    switch (quality) {
        case OggQuality::Compact: return 0.2f;
        case OggQuality::Standard: return 0.4f;
        case OggQuality::High: return 0.7f;
    }
    return -2.0f;
}
using OggExportResult = Mp3ExportResult;
namespace oggdetail {
#ifdef NTK_OGG_USE_VORBIS
// Xiph libogg/libvorbis BSD-style license texts must accompany redistributions.
template<typename ReadPcm, typename WriteBytes>
const wchar_t* encodeVorbis(std::uint32_t samples, unsigned rate, float quality, int serial,
                            ReadPcm&& readPcm, WriteBytes&& writeBytes) {
    struct Encoder {
        vorbis_info info{};
        vorbis_comment comment{};
        vorbis_dsp_state dsp{};
        vorbis_block block{};
        ogg_stream_state stream{};
        bool haveDsp = false, haveBlock = false, haveStream = false;
        Encoder() { vorbis_info_init(&info); vorbis_comment_init(&comment); }
        ~Encoder() {
            if (haveStream) ogg_stream_clear(&stream);
            if (haveBlock) vorbis_block_clear(&block);
            if (haveDsp) vorbis_dsp_clear(&dsp);
            vorbis_comment_clear(&comment);
            vorbis_info_clear(&info);
        }
    } enc;
    if (vorbis_encode_init_vbr(&enc.info, 1, static_cast<long>(rate), quality))
        return L"The Ogg Vorbis encoder rejected this quality or sample rate";
    if (vorbis_analysis_init(&enc.dsp, &enc.info)) return L"Cannot start Ogg Vorbis analysis";
    enc.haveDsp = true;
    if (vorbis_block_init(&enc.dsp, &enc.block)) return L"Cannot allocate Ogg Vorbis audio buffers";
    enc.haveBlock = true;
    if (ogg_stream_init(&enc.stream, serial)) return L"Cannot start the Ogg stream";
    enc.haveStream = true;
    ogg_packet ident{}, comments{}, setup{};
    if (vorbis_analysis_headerout(&enc.dsp, &enc.comment, &ident, &comments, &setup) ||
        ogg_stream_packetin(&enc.stream, &ident) || ogg_stream_packetin(&enc.stream, &comments) ||
        ogg_stream_packetin(&enc.stream, &setup)) return L"Cannot write Ogg Vorbis headers";
    bool eos = false;
    auto emit = [&](const ogg_page& page) {
        if (page.header_len < 0 || page.body_len < 0 || eos) return false;
        if (!writeBytes(page.header, static_cast<unsigned>(page.header_len)) ||
            (page.body_len && !writeBytes(page.body, static_cast<unsigned>(page.body_len)))) return false;
        if (ogg_page_eos(&page)) {
            if (ogg_page_granulepos(&page) != samples) return false;
            eos = true;
        }
        return true;
    };
    ogg_page page{};
    while (ogg_stream_flush(&enc.stream, &page))
        if (!emit(page)) return L"Cannot save Ogg Vorbis headers";
    std::array<std::int16_t, 4096> pcm{};
    std::uint32_t remaining = samples;
    for (;;) {
        const auto count = (std::min)(remaining, static_cast<std::uint32_t>(pcm.size()));
        if (count) {
            if (!readPcm(pcm.data(), count)) return L"Cannot read the entire source WAV";
            auto** analysis = vorbis_analysis_buffer(&enc.dsp, static_cast<int>(count));
            if (!analysis || !analysis[0]) return L"Cannot prepare the Ogg Vorbis input buffer";
            for (unsigned i = 0; i < count; ++i) analysis[0][i] = pcm[i] / 32768.0f;
        }
        if (vorbis_analysis_wrote(&enc.dsp, static_cast<int>(count)))
            return L"Cannot send the WAV samples for Ogg encoding";
        remaining -= count;
        int block = 0;
        while ((block = vorbis_analysis_blockout(&enc.dsp, &enc.block)) > 0) {
            if (vorbis_analysis(&enc.block, nullptr) || vorbis_bitrate_addblock(&enc.block))
                return L"Cannot encode an Ogg Vorbis audio block";
            ogg_packet packet{};
            int available = 0;
            while ((available = vorbis_bitrate_flushpacket(&enc.dsp, &packet)) > 0) {
                if (ogg_stream_packetin(&enc.stream, &packet)) return L"Cannot queue Ogg audio";
                while (ogg_stream_pageout(&enc.stream, &page))
                    if (!emit(page)) return L"Cannot save Ogg audio";
            }
            if (available < 0) return L"Cannot finish an Ogg audio packet";
        }
        if (block < 0) return L"Cannot finish an Ogg audio block";
        if (!count) break;
    }
    while (ogg_stream_flush(&enc.stream, &page))
        if (!emit(page)) return L"Cannot save final Ogg audio";
    return eos ? nullptr : L"The Ogg stream ended prematurely";
}
inline OggExportResult write(const mp3detail::File& input, mp3detail::Source source,
                            const wchar_t* temporary, float quality) {
    using mp3detail::failure;
    const mp3detail::File out(CreateFileW(temporary, GENERIC_WRITE, 0, nullptr, TRUNCATE_EXISTING,
                                          FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (out.h == INVALID_HANDLE_VALUE)
        return failure(L"Cannot open the temporary Ogg file", HRESULT_FROM_WIN32(GetLastError()));
    GUID id{};
    const auto hr = CoCreateGuid(&id);
    if (FAILED(hr)) return failure(L"Cannot name the Ogg recording stream", hr);
    const auto error = encodeVorbis(source.bytes/2, source.rate, quality, static_cast<int>(id.Data1 & 0x7fffffffu),
        [&](std::int16_t* p, unsigned count) { return input.read(p, count*2); },
        [&](const unsigned char* p, unsigned count) {
            DWORD saved = 0;
            return WriteFile(out.h, p, count, &saved, nullptr) && saved == count;
        });
    if (error) return {false, std::wstring(error) + L". The WAV was kept."};
    if (!FlushFileBuffers(out.h))
        return failure(L"Cannot save Ogg audio to disk", HRESULT_FROM_WIN32(GetLastError()));
    return {true, {}};
}
#endif
inline bool verifyHeader(const wchar_t* path, unsigned rate) {
    const mp3detail::File f(CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                       FILE_ATTRIBUTE_NORMAL, nullptr));
    std::array<BYTE, 27> header{};
    std::array<BYTE, 255> lace{};
    std::array<BYTE, 30> ident{};
    if (!f.read(header.data(), static_cast<DWORD>(header.size())) ||
        std::memcmp(header.data(), "OggS", 4) != 0 || header[4] != 0 || header[5] != 2 ||
        !header[26] || !f.read(lace.data(), header[26]) || lace[0] != static_cast<BYTE>(ident.size()) ||
        !f.read(ident.data(), static_cast<DWORD>(ident.size()))) return false;
    return ident[0] == 1 && std::memcmp(ident.data()+1, "vorbis", 6) == 0 &&
           mp3detail::le32(ident.data()+7) == 0 && ident[11] == 1 &&
           mp3detail::le32(ident.data()+12) == rate && (ident[29] & 1);
}
} // namespace oggdetail

// Completed Recorder mono WAV only. Call on an export worker, not the live capture callback.
inline OggExportResult exportOgg(const std::wstring& wav, const std::wstring& ogg,
                                 OggQuality quality = kDefaultOggQuality) {
#ifndef NTK_OGG_USE_VORBIS
    (void)wav; (void)ogg; (void)quality;
    return {false, L"Ogg Vorbis export is not available in this build. The WAV was kept."};
#else
    using namespace mp3detail;
    const auto factor = oggQualityFactor(quality);
    if (factor < 0) return {false, L"Choose a supported Ogg quality. The WAV was kept."};
    if (ogg.size() < 5 || _wcsicmp(ogg.c_str()+ogg.size()-4, L".ogg") != 0)
        return {false, L"Choose an .ogg destination. The WAV was kept."};
    wchar_t full[MAX_PATH]{}, *name = nullptr;
    const auto chars = GetFullPathNameW(ogg.c_str(), MAX_PATH, full, &name);
    if (!chars || chars >= MAX_PATH || !name || !name[0])
        return {false, L"Choose a shorter local Ogg path. The WAV was kept."};
    const std::wstring destination(full);
    if (GetFileAttributesW(destination.c_str()) != INVALID_FILE_ATTRIBUTES)
        return {false, L"An Ogg file with that name already exists. The WAV was kept."};
    const File input(CreateFileW(wav.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    const auto src = inspect(input);
    if (!src.ok) return {false, L"Ogg export requires a completed, non-empty Recorder WAV (44.1 or 48 kHz). The WAV was kept."};
    *name = L'\0';
    Temp temporary;
    if (!GetTempFileNameW(full, L"NTK", 0, temporary.path))
        return failure(L"Cannot create a temporary file for Ogg export", HRESULT_FROM_WIN32(GetLastError()));
    temporary.owned = true;
    const auto result = oggdetail::write(input, src, temporary.path, factor);
    if (!result.ok) return result;
    if (!oggdetail::verifyHeader(temporary.path, src.rate))
        return {false, L"The generated file did not have the expected Ogg Vorbis format. The WAV was kept."};
    if (!MoveFileExW(temporary.path, destination.c_str(), MOVEFILE_WRITE_THROUGH))
        return failure(L"Cannot save the final Ogg file", HRESULT_FROM_WIN32(GetLastError()));
    temporary.owned = false;
    return {true, {}};
#endif
}
} // namespace ntk
