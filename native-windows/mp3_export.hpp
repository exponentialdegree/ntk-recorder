#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mmreg.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <string>

// Optional, explicitly linked LAME backend. A redistributed static build needs
// LGPL notices, exact matching LAME source and user-relinkable application objects.
#ifdef NTK_MP3_USE_LAME
#include <lame.h>
#endif

namespace ntk {
inline constexpr unsigned kDefaultMp3Kbps = 128;
inline constexpr std::array<unsigned, 5> kMp3Bitrates{96,128,192,256,320};
constexpr bool isMp3Bitrate(unsigned kbps) {
    for (const auto preset : kMp3Bitrates) if (preset == kbps) return true;
    return false;
}
struct Mp3ExportResult { bool ok; std::wstring error; };

namespace mp3detail {
struct File {
    HANDLE h = INVALID_HANDLE_VALUE;
    explicit File(HANDLE value) : h(value) {}
    ~File() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); }
    File(const File&) = delete;
    File& operator=(const File&) = delete;
    bool read(void* data, DWORD size) const {
        DWORD read = 0;
        return ReadFile(h, data, size, &read, nullptr) && read == size;
    }
    bool seek(LONGLONG offset) const {
        LARGE_INTEGER position{};
        position.QuadPart = offset;
        return SetFilePointerEx(h, position, nullptr, FILE_BEGIN) != FALSE;
    }
};
struct Temp {
    wchar_t path[MAX_PATH]{};
    bool owned = false;
    ~Temp() { if (owned) DeleteFileW(path); }
};
template <typename T> struct Com {
    T* p = nullptr;
    Com() = default;
    ~Com() { if (p) p->Release(); }
    Com(const Com&) = delete;
    Com& operator=(const Com&) = delete;
    T* operator->() const { return p; }
};
struct Sink : Com<IMFMediaSink> {
    ~Sink() { if (p) p->Shutdown(); }
};
struct Dll {
    HMODULE h;
    explicit Dll(const wchar_t* name) : h(LoadLibraryExW(name, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {}
    ~Dll() { if (h) FreeLibrary(h); }
    Dll(const Dll&) = delete;
    Dll& operator=(const Dll&) = delete;
    template <typename T> T get(const char* name) const {
        // Avoid incompatible-function-pointer cast warnings with both MSVC and Clang.
        auto raw = h ? GetProcAddress(h, name) : nullptr;
        T result = nullptr;
        static_assert(sizeof(result) == sizeof(raw), "Windows function-pointer ABI");
        std::memcpy(&result, &raw, sizeof(result));
        return result;
    }
};
struct Foundation {
    Dll platform{L"mfplat.dll"}, media{L"mf.dll"}, readwrite{L"mfreadwrite.dll"};
    decltype(&MFStartup) startup = platform.get<decltype(&MFStartup)>("MFStartup");
    decltype(&MFShutdown) shutdown = platform.get<decltype(&MFShutdown)>("MFShutdown");
    decltype(&MFCreateFile) createFile = platform.get<decltype(&MFCreateFile)>("MFCreateFile");
    decltype(&MFCreateMP3MediaSink) createSink = media.get<decltype(&MFCreateMP3MediaSink)>("MFCreateMP3MediaSink");
    decltype(&MFCreateSinkWriterFromMediaSink) createWriter = readwrite.get<decltype(&MFCreateSinkWriterFromMediaSink)>("MFCreateSinkWriterFromMediaSink");
    decltype(&MFCreateMediaType) createType = platform.get<decltype(&MFCreateMediaType)>("MFCreateMediaType");
    decltype(&MFInitMediaTypeFromWaveFormatEx) initType = platform.get<decltype(&MFInitMediaTypeFromWaveFormatEx)>("MFInitMediaTypeFromWaveFormatEx");
    decltype(&MFCreateSample) createSample = platform.get<decltype(&MFCreateSample)>("MFCreateSample");
    decltype(&MFCreateMemoryBuffer) createBuffer = platform.get<decltype(&MFCreateMemoryBuffer)>("MFCreateMemoryBuffer");
    bool started = false;
    bool available() const { return startup && shutdown && createFile && createSink && createWriter &&
        createType && initType && createSample && createBuffer; }
    ~Foundation() { if (started) shutdown(); }
};
struct ComApartment {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ~ComApartment() { if (SUCCEEDED(hr)) CoUninitialize(); }
};
inline std::uint32_t le32(const BYTE* b) {
    return std::uint32_t(b[0]) | (std::uint32_t(b[1]) << 8) |
        (std::uint32_t(b[2]) << 16) | (std::uint32_t(b[3]) << 24);
}
inline std::uint16_t le16(const BYTE* b) { return std::uint16_t(b[0] | (unsigned(b[1]) << 8)); }
struct Source { bool ok = false; unsigned rate = 0; DWORD bytes = 0; };
inline Source inspect(const File& file) {
    BYTE h[44]{};
    LARGE_INTEGER length{};
    if (!GetFileSizeEx(file.h, &length) || !file.read(h, sizeof h) ||
        std::memcmp(h, "RIFF", 4) || std::memcmp(h+8, "WAVEfmt ", 8) ||
        std::memcmp(h+36, "data", 4) || le32(h+16) != 16 || le16(h+20) != 1 ||
        le16(h+22) != 1 || le16(h+32) != 2 || le16(h+34) != 16) return {};
    const auto rate = le32(h+24), bytes = le32(h+40);
    if ((rate != 44100 && rate != 48000) || !bytes || (bytes & 1) ||
        le32(h+28) != rate*2 || std::uint64_t(le32(h+4)) != std::uint64_t(bytes)+36 ||
        length.QuadPart != static_cast<LONGLONG>(bytes)+44) return {};
    return {true, rate, bytes};
}
inline Mp3ExportResult failure(const wchar_t* where, HRESULT hr) {
    const auto code = std::uint32_t(hr);
    wchar_t hex[9]{};
    for (unsigned i=0; i<8; ++i) hex[i] = L"0123456789ABCDEF"[(code >> (28-4*i)) & 15];
    return {false, std::wstring(where) + L" (0x" + hex + L"). The WAV was kept."};
}
inline Mp3ExportResult write(const File& input, Source source, const wchar_t* temporary, unsigned kbps) {
    ComApartment com;
    if (FAILED(com.hr) && com.hr != RPC_E_CHANGED_MODE) return failure(L"Cannot initialize Windows audio services", com.hr);
    Foundation mf;
    if (!mf.available()) return {false, L"Windows Media Foundation is unavailable. The WAV was kept."};
    HRESULT hr = mf.startup(MF_VERSION, MFSTARTUP_FULL);
    if (FAILED(hr)) return failure(L"Cannot start Windows Media Foundation", hr);
    mf.started = true;
    Com<IMFByteStream> stream;
    Sink sink;
    Com<IMFSinkWriter> writer;
    Com<IMFMediaType> outputType, inputType;
    hr = mf.createFile(MF_ACCESSMODE_WRITE, MF_OPENMODE_DELETE_IF_EXIST, MF_FILEFLAGS_NONE, temporary, &stream.p);
    if (FAILED(hr)) return failure(L"Cannot open the temporary MP3", hr);
    hr = mf.createSink(stream.p, &sink.p);
    if (FAILED(hr)) return failure(L"Cannot create the Windows MP3 file writer", hr);
    MPEGLAYER3WAVEFORMAT mp3{};
    mp3.wfx.wFormatTag = WAVE_FORMAT_MPEGLAYER3;
    mp3.wfx.nChannels = 1;
    mp3.wfx.nSamplesPerSec = source.rate;
    mp3.wfx.nAvgBytesPerSec = kbps * 125;
    mp3.wfx.nBlockAlign = 1;
    mp3.wfx.cbSize = MPEGLAYER3_WFX_EXTRA_BYTES;
    mp3.wID = MPEGLAYER3_ID_MPEG;
    mp3.fdwFlags = MPEGLAYER3_FLAG_PADDING_ISO;
    mp3.nBlockSize = static_cast<WORD>((144000u * kbps)/source.rate);
    mp3.nFramesPerBlock = 1;
    WAVEFORMATEX pcm{};
    pcm.wFormatTag = WAVE_FORMAT_PCM;
    pcm.nChannels = 1;
    pcm.nSamplesPerSec = source.rate;
    pcm.nAvgBytesPerSec = source.rate*2;
    pcm.nBlockAlign = 2;
    pcm.wBitsPerSample = 16;
    // MP3 sink has one pre-existing stream. AddStream would attempt to add a
    // second stream and return MF_E_STREAMSINKS_FIXED.
    Com<IMFStreamSink> audio;
    Com<IMFMediaTypeHandler> media;
    constexpr DWORD index = 0;
    if (FAILED(hr = mf.createType(&outputType.p)) ||
        FAILED(hr = mf.initType(outputType.p, &mp3.wfx, sizeof mp3)) ||
        FAILED(hr = sink.p->GetStreamSinkByIndex(index, &audio.p)) ||
        FAILED(hr = audio->GetMediaTypeHandler(&media.p)) ||
        FAILED(hr = media->SetCurrentMediaType(outputType.p)))
        return failure(L"Cannot configure the existing Windows MP3 stream", hr);
    if (FAILED(hr = mf.createWriter(sink.p, nullptr, &writer.p)))
        return failure(L"Cannot create the MP3 sink writer", hr);
    if (FAILED(hr = mf.createType(&inputType.p)) ||
        FAILED(hr = mf.initType(inputType.p, &pcm, sizeof pcm)))
        return failure(L"Cannot prepare the 16-bit mono input media type", hr);
    if (FAILED(hr = writer->SetInputMediaType(index, inputType.p, nullptr)))
        return failure(L"The Windows MP3 encoder did not accept the PCM input format for this preset", hr);
    if (FAILED(hr = writer->BeginWriting()))
        return failure(L"The Windows MP3 encoder could not begin writing this preset", hr);
    constexpr DWORD limit = 32768;
    DWORD remaining = source.bytes;
    LONGLONG at = 0;
    while (remaining) {
        const DWORD count = (std::min)(limit, remaining);
        Com<IMFMediaBuffer> buffer;
        Com<IMFSample> sample;
        BYTE* bytes = nullptr;
        if (FAILED(hr = mf.createBuffer(count, &buffer.p)) ||
            FAILED(hr = buffer->Lock(&bytes, nullptr, nullptr)))
            return failure(L"Cannot create the MP3 audio buffer", hr);
        const bool read = input.read(bytes, count);
        hr = buffer->Unlock();
        if (!read) return {false, L"Cannot read the full recording. The WAV was kept."};
        const LONGLONG next = at + count/2;
        const auto start = at*10000000/source.rate, end = next*10000000/source.rate;
        if (FAILED(hr) || FAILED(hr = buffer->SetCurrentLength(count)) ||
            FAILED(hr = mf.createSample(&sample.p)) || FAILED(hr = sample->AddBuffer(buffer.p)) ||
            FAILED(hr = sample->SetSampleTime(start)) || FAILED(hr = sample->SetSampleDuration(end-start)) ||
            FAILED(hr = writer->WriteSample(index, sample.p)))
            return failure(L"Cannot write MP3 audio", hr);
        at = next;
        remaining -= count;
    }
    if (FAILED(hr = writer->Finalize())) return failure(L"Cannot finalize the MP3", hr);
    return {true, {}};
}
#ifdef NTK_MP3_USE_LAME
// The same bounded streaming loop can be exercised with in-memory test I/O.
template<typename ReadPcm, typename WriteMp3>
const wchar_t* encodeLame(std::uint32_t samples, unsigned rate, unsigned kbps,
                         ReadPcm&& readPcm, WriteMp3&& writeMp3) {
    struct Encoder {
        lame_t handle = lame_init();
        ~Encoder() { if (handle) lame_close(handle); }
    } encoder;
    const auto lame = encoder.handle;
    if (!lame) return L"Cannot allocate the MP3 encoder";
    lame_set_write_id3tag_automatic(lame, 0);
    // Raw CBR MPEG stream: no leading VBR tag with a different bitrate.
    if (lame_set_bWriteVbrTag(lame, 0) < 0 || lame_set_num_samples(lame, samples) < 0 ||
        lame_set_num_channels(lame, 1) < 0 || lame_set_mode(lame, MONO) < 0 ||
        lame_set_in_samplerate(lame, static_cast<int>(rate)) < 0 ||
        lame_set_out_samplerate(lame, static_cast<int>(rate)) < 0 ||
        lame_set_VBR(lame, vbr_off) < 0 || lame_set_brate(lame, static_cast<int>(kbps)) < 0 ||
        lame_set_quality(lame, 2) < 0 || lame_init_params(lame) < 0)
        return L"The MP3 encoder did not accept this preset";
    static_assert(sizeof(short) == 2, "LAME expects signed 16-bit PCM");
    std::array<short, 4096> pcm{};
    // LAME's documented per-call upper bound is 1.25 * samples + 7200.
    std::array<unsigned char, pcm.size()*5/4+7200> mp3{};
    while (samples) {
        const auto count = (std::min)(samples, static_cast<std::uint32_t>(pcm.size()));
        if (!readPcm(pcm.data(), count)) return L"Cannot read all of the WAV";
        // For mono the right channel is ignored. Pass a valid buffer defensively.
        const int written = lame_encode_buffer(lame, pcm.data(), pcm.data(),
                                                static_cast<int>(count), mp3.data(), static_cast<int>(mp3.size()));
        if (written < 0) return L"Cannot encode MP3 audio";
        if (written && !writeMp3(mp3.data(), static_cast<unsigned>(written))) return L"Cannot write MP3 audio";
        samples -= count;
    }
    const auto written = lame_encode_flush(lame, mp3.data(), static_cast<int>(mp3.size()));
    if (written < 0) return L"Cannot finish MP3 encoding";
    if (written && !writeMp3(mp3.data(), static_cast<unsigned>(written))) return L"Cannot write final MP3 audio";
    return nullptr;
}
inline Mp3ExportResult writeLame(const File& input, Source source, const wchar_t* temporary, unsigned kbps) {
    const File output(CreateFileW(temporary, GENERIC_WRITE, 0, nullptr, TRUNCATE_EXISTING,
                                  FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (output.h == INVALID_HANDLE_VALUE)
        return failure(L"Cannot open the temporary MP3", HRESULT_FROM_WIN32(GetLastError()));
    const auto error = encodeLame(source.bytes/2, source.rate, kbps,
        [&](short* p, unsigned count) { return input.read(p, count*2); },
        [&](const unsigned char* p, unsigned count) {
            DWORD saved = 0;
            return WriteFile(output.h, p, count, &saved, nullptr) && saved == count;
        });
    if (error) return {false, std::wstring(error) + L". The WAV was kept."};
    if (!FlushFileBuffers(output.h))
        return failure(L"Cannot save the MP3 audio to disk", HRESULT_FROM_WIN32(GetLastError()));
    return {true, {}};
}
#endif
inline bool verifyOutput(const wchar_t* path, unsigned kbps, unsigned rate) {
    File file(CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    BYTE buf[10]{};
    LARGE_INTEGER length{};
    if (!GetFileSizeEx(file.h, &length) || !file.read(buf, sizeof buf)) return false;
    LONGLONG position = 0;
    if (std::memcmp(buf, "ID3", 3) == 0) {
        if ((buf[6]|buf[7]|buf[8]|buf[9]) & 0x80) return false;
        position = 10 + ((unsigned(buf[6])<<21) | (unsigned(buf[7])<<14) | (unsigned(buf[8])<<7) | buf[9]);
        if (buf[5] & 0x10) position += 10; // ID3v2.4 footer if flagged.
    }
    // Verify the first full frame (not merely an ID3 header); this does not replace a decode test.
    if (!file.seek(position) || !file.read(buf, 4) || buf[0] != 0xff ||
        (buf[1] & 0xfe) != 0xfa || (buf[3] & 0xc0) != 0xc0) return false;
    constexpr unsigned bitrates[] = {0,32,40,48,56,64,80,96,112,128,160,192,224,256,320,0};
    constexpr unsigned rates[] = {44100,48000,32000,0};
    return bitrates[buf[2] >> 4] == kbps && rates[(buf[2] >> 2) & 3] == rate &&
        position + ((144000u*kbps)/rate) + ((buf[2] >> 1)&1) <= length.QuadPart;
}
} // namespace mp3detail

// Windows Media Foundation MP3 encoder (Windows 8+, subject to installed components).
// Finalized native Recorder WAV only. Call on a background export worker, not on a capture callback.
inline Mp3ExportResult exportMp3(const std::wstring& wav, const std::wstring& mp3,
                                 unsigned kbps = kDefaultMp3Kbps) {
    using namespace mp3detail;
    if (!isMp3Bitrate(kbps)) return {false, L"Choose a supported MP3 bitrate. The WAV was kept."};
    if (mp3.size() < 5 || _wcsicmp(mp3.c_str()+mp3.size()-4, L".mp3") != 0)
        return {false, L"Choose an .mp3 destination. The WAV was kept."};
    wchar_t full[MAX_PATH]{}, *name = nullptr;
    const auto chars = GetFullPathNameW(mp3.c_str(), MAX_PATH, full, &name);
    if (!chars || chars >= MAX_PATH || !name || !name[0])
        return {false, L"The MP3 path is not supported. Choose a shorter local path. The WAV was kept."};
    const std::wstring destination(full);
    if (GetFileAttributesW(destination.c_str()) != INVALID_FILE_ATTRIBUTES)
        return {false, L"An MP3 with that name already exists. The WAV was kept."};
    File input(CreateFileW(wav.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    const auto src = inspect(input);
    if (!src.ok) return {false, L"MP3 export requires a completed, non-empty Recorder WAV (44.1 or 48 kHz). The WAV was kept."};
    *name = L'\0';
    Temp temporary;
    if (!GetTempFileNameW(full, L"NTK", 0, temporary.path))
        return failure(L"Cannot create a temporary file for MP3 export", HRESULT_FROM_WIN32(GetLastError()));
    temporary.owned = true;
#ifdef NTK_MP3_USE_LAME
    const auto result = writeLame(input, src, temporary.path, kbps);
#else
    const auto result = write(input, src, temporary.path, kbps);
#endif
    if (!result.ok) return result;
    if (!verifyOutput(temporary.path, kbps, src.rate))
        return {false, L"The generated MP3 did not match the requested bitrate, rate or channel count. The WAV was kept."};
    // No COPY_ALLOWED and no REPLACE_EXISTING: rename on the same filesystem, never overwrite.
    if (!MoveFileExW(temporary.path, destination.c_str(), MOVEFILE_WRITE_THROUGH))
        return failure(L"Cannot save the final MP3", HRESULT_FROM_WIN32(GetLastError()));
    temporary.owned = false;
    return {true, {}};
}
} // namespace ntk
