#pragma once

// Shares the finalized Recorder WAV parser, Win32 handles and delay-loading
// helpers with MP3. AAC has its own codec and container; no LAME calls are made.
#include "mp3_export.hpp"
#include <mferror.h>
#ifdef _MSC_VER
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "ole32.lib")
#endif

namespace ntk {
inline constexpr unsigned kDefaultAacKbps = 128;
inline constexpr std::array<unsigned, 4> kAacBitrates{96,128,160,192};
constexpr bool isAacBitrate(unsigned kbps) {
    for (const auto preset : kAacBitrates) if (preset == kbps) return true;
    return false;
}
struct AacExportResult { bool ok; std::wstring error; };

namespace aacdetail {
using mp3detail::Com;
using mp3detail::File;
using mp3detail::Source;

struct Foundation {
    mp3detail::Dll platform{L"mfplat.dll"}, readwrite{L"mfreadwrite.dll"};
    decltype(&MFStartup) startup = platform.get<decltype(&MFStartup)>("MFStartup");
    decltype(&MFShutdown) shutdown = platform.get<decltype(&MFShutdown)>("MFShutdown");
    decltype(&MFCreateFile) createFile = platform.get<decltype(&MFCreateFile)>("MFCreateFile");
    decltype(&MFCreateSinkWriterFromURL) createWriter =
        readwrite.get<decltype(&MFCreateSinkWriterFromURL)>("MFCreateSinkWriterFromURL");
    decltype(&MFCreateAttributes) createAttributes =
        platform.get<decltype(&MFCreateAttributes)>("MFCreateAttributes");
    decltype(&MFCreateMediaType) createType = platform.get<decltype(&MFCreateMediaType)>("MFCreateMediaType");
    decltype(&MFInitMediaTypeFromWaveFormatEx) initType =
        platform.get<decltype(&MFInitMediaTypeFromWaveFormatEx)>("MFInitMediaTypeFromWaveFormatEx");
    decltype(&MFCreateSample) createSample = platform.get<decltype(&MFCreateSample)>("MFCreateSample");
    decltype(&MFCreateMemoryBuffer) createBuffer =
        platform.get<decltype(&MFCreateMemoryBuffer)>("MFCreateMemoryBuffer");
    bool started = false;
    bool available() const { return startup && shutdown && createFile && createWriter &&
        createAttributes && createType && initType && createSample && createBuffer; }
    ~Foundation() { if (started) shutdown(); }
};

inline AacExportResult failure(const wchar_t* where, HRESULT hr) {
    return {false, mp3detail::failure(where, hr).error};
}

inline AacExportResult write(const File& input, Source source, const wchar_t* temporary, unsigned kbps) {
    mp3detail::ComApartment com;
    if (FAILED(com.hr) && com.hr != RPC_E_CHANGED_MODE)
        return failure(L"Cannot initialize Windows audio services", com.hr);
    Foundation mf;
    if (!mf.available())
        return {false, L"The Windows AAC feature is unavailable. On Windows N, check the Media Feature Pack. The WAV was kept."};
    HRESULT hr = mf.startup(MF_VERSION, MFSTARTUP_FULL);
    if (FAILED(hr)) return failure(L"Cannot start Windows Media Foundation", hr);
    mf.started = true;

    Com<IMFByteStream> stream;
    Com<IMFAttributes> settings;
    Com<IMFMediaType> encoded, pcm;
    Com<IMFSinkWriter> writer;
    DWORD index = 0;

    // Reserved .tmp path. Select the MPEG-4 container explicitly; missing or
    // misleading suffixes do not affect the format. Unlike a precreated fixed
    // IMFMediaSink, this writer is documented to accept AddStream.
    if (FAILED(hr = mf.createFile(MF_ACCESSMODE_WRITE, MF_OPENMODE_FAIL_IF_NOT_EXIST,
                                  MF_FILEFLAGS_NONE, temporary, &stream.p)) ||
        FAILED(hr = mf.createAttributes(&settings.p, 1)) ||
        FAILED(hr = settings->SetGUID(MF_TRANSCODE_CONTAINERTYPE, MFTranscodeContainerType_MPEG4)) ||
        FAILED(hr = mf.createWriter(nullptr, stream.p, settings.p, &writer.p)))
        return failure(L"Cannot create the Windows M4A file writer", hr);

    // Microsoft AAC-LC MFT accepts 16-bit PCM at 44.1/48 kHz. AAC payload 0 is
    // raw AAC access units (no ADTS headers), as needed inside MP4.
    if (FAILED(hr = mf.createType(&encoded.p)) ||
        FAILED(hr = encoded->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio)) ||
        FAILED(hr = encoded->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC)) ||
        FAILED(hr = encoded->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16)) ||
        FAILED(hr = encoded->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, source.rate)) ||
        FAILED(hr = encoded->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 1)) ||
        FAILED(hr = encoded->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, kbps * 125)) ||
        FAILED(hr = encoded->SetUINT32(MF_MT_AAC_PAYLOAD_TYPE, 0)) ||
        FAILED(hr = encoded->SetUINT32(MF_MT_AAC_AUDIO_PROFILE_LEVEL_INDICATION, 0x29)) ||
        FAILED(hr = writer->AddStream(encoded.p, &index)))
        return failure(L"Cannot configure the AAC track", hr);

    WAVEFORMATEX format{};
    format.wFormatTag = WAVE_FORMAT_PCM;
    format.nChannels = 1;
    format.nSamplesPerSec = source.rate;
    format.nAvgBytesPerSec = source.rate * 2;
    format.nBlockAlign = 2;
    format.wBitsPerSample = 16;
    if (FAILED(hr = mf.createType(&pcm.p)) ||
        FAILED(hr = mf.initType(pcm.p, &format, sizeof format)) ||
        FAILED(hr = writer->SetInputMediaType(index, pcm.p, nullptr)) ||
        FAILED(hr = writer->BeginWriting())) {
        if (hr == MF_E_TOPO_CODEC_NOT_FOUND)
            return failure(L"The Windows AAC encoder is missing. On Windows N, check the Media Feature Pack", hr);
        return failure(L"The Windows AAC encoder could not start this preset", hr);
    }

    DWORD remaining = source.bytes;
    LONGLONG at = 0;
    while (remaining) {
        const DWORD count = (std::min)(DWORD{8192}, remaining); // four 1024-sample AAC frames
        Com<IMFMediaBuffer> buffer;
        Com<IMFSample> sample;
        BYTE* bytes = nullptr;
        if (FAILED(hr = mf.createBuffer(count, &buffer.p)) ||
            FAILED(hr = buffer->Lock(&bytes, nullptr, nullptr)))
            return failure(L"Cannot allocate AAC export audio buffer", hr);
        const bool read = input.read(bytes, count);
        hr = buffer->Unlock();
        if (!read) return {false, L"Cannot read the full recording. The WAV was kept."};
        const auto next = at + count/2;
        const auto start = at*10000000/source.rate, end = next*10000000/source.rate;
        if (FAILED(hr) || FAILED(hr = buffer->SetCurrentLength(count)) ||
            FAILED(hr = mf.createSample(&sample.p)) || FAILED(hr = sample->AddBuffer(buffer.p)) ||
            FAILED(hr = sample->SetSampleTime(start)) || FAILED(hr = sample->SetSampleDuration(end-start)) ||
            FAILED(hr = writer->WriteSample(index, sample.p)))
            return failure(L"Cannot encode or write AAC audio", hr);
        at = next;
        remaining -= count;
    }
    if (FAILED(hr = writer->Finalize())) return failure(L"Cannot finalize the M4A recording", hr);
    // Release the sink writer before the caller reopens the completed container.
    return {true, {}};
}

inline std::uint32_t be32(const BYTE* p) {
    return (std::uint32_t(p[0]) << 24) | (std::uint32_t(p[1]) << 16) |
        (std::uint32_t(p[2]) << 8) | p[3];
}

// Low-overhead defense against incomplete or mislabeled output. CI must also
// externally verify AAC-LC, channels, sample rate, duration, and actual decode.
inline bool verifyOutput(const wchar_t* path) {
    File file(CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                          FILE_ATTRIBUTE_NORMAL, nullptr));
    LARGE_INTEGER length{};
    if (file.h == INVALID_HANDLE_VALUE || !GetFileSizeEx(file.h, &length) || length.QuadPart < 32) return false;
    bool media = false, metadata = false;
    const auto total = static_cast<std::uint64_t>(length.QuadPart);
    std::uint64_t at = 0;
    for (unsigned boxes = 0; at < total && boxes < 128; ++boxes) {
        BYTE header[16]{};
        if (total-at < 8 || !file.seek(static_cast<LONGLONG>(at)) || !file.read(header, 8)) return false;
        std::uint64_t size = be32(header), head = 8;
        if (size == 1) {
            if (total-at < 16 || !file.read(header+8, 8)) return false;
            size = (std::uint64_t(be32(header+8)) << 32) | be32(header+12);
            head = 16;
        } else if (!size) size = total - at;
        if (size < head || size > total-at) return false;
        if (at == 0 && (std::memcmp(header+4, "ftyp", 4) || size < head+8)) return false;
        if (std::memcmp(header+4, "moov", 4) == 0 && size > head) metadata = true;
        if (std::memcmp(header+4, "mdat", 4) == 0 && size > head) media = true;
        at += size;
    }
    return at == total && metadata && media;
}
} // namespace aacdetail

// Call off the capture/UI thread after the Recorder WAV has been finalized.
// Never deletes the WAV; never overwrites an existing M4A.
inline AacExportResult exportAac(const std::wstring& wav, const std::wstring& m4a,
                                 unsigned kbps = kDefaultAacKbps) {
    if (!isAacBitrate(kbps)) return {false, L"Choose 96, 128, 160 or 192 kbps for AAC. The WAV was kept."};
    if (m4a.size() < 5 || _wcsicmp(m4a.c_str()+m4a.size()-4, L".m4a") != 0)
        return {false, L"Choose an .m4a destination. The WAV was kept."};
    wchar_t full[MAX_PATH]{}, *name = nullptr;
    const auto chars = GetFullPathNameW(m4a.c_str(), MAX_PATH, full, &name);
    if (!chars || chars >= MAX_PATH || !name || !name[0])
        return {false, L"Choose a shorter local M4A path. The WAV was kept."};
    const std::wstring destination(full);
    if (GetFileAttributesW(destination.c_str()) != INVALID_FILE_ATTRIBUTES)
        return {false, L"An M4A with that name already exists. The WAV was kept."};
    const mp3detail::File input(CreateFileW(wav.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    const auto source = mp3detail::inspect(input);
    if (!source.ok)
        return {false, L"AAC export requires a completed, non-empty Recorder WAV (44.1 or 48 kHz). The WAV was kept."};

    *name = L'\0';
    mp3detail::Temp temporary;
    if (!GetTempFileNameW(full, L"NTK", 0, temporary.path))
        return aacdetail::failure(L"Cannot create a temporary file for M4A export", HRESULT_FROM_WIN32(GetLastError()));
    temporary.owned = true;
    const auto result = aacdetail::write(input, source, temporary.path, kbps);
    if (!result.ok) return result;
    if (!aacdetail::verifyOutput(temporary.path))
        return {false, L"The M4A did not contain a finalized MPEG-4 container. The WAV was kept."};
    {
        const mp3detail::File output(CreateFileW(temporary.path, GENERIC_WRITE, 0, nullptr,
            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
        if (output.h == INVALID_HANDLE_VALUE || !FlushFileBuffers(output.h))
            return aacdetail::failure(L"Cannot flush the M4A to disk", HRESULT_FROM_WIN32(GetLastError()));
    }
    if (!MoveFileExW(temporary.path, destination.c_str(), MOVEFILE_WRITE_THROUGH))
        return aacdetail::failure(L"Cannot save the final M4A", HRESULT_FROM_WIN32(GetLastError()));
    temporary.owned = false;
    return {true, {}};
}
} // namespace ntk
