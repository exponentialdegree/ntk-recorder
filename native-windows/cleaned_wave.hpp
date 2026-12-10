#pragma once
#include <windows.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include "wav_core.hpp"
#include "speech_cleanup.hpp"
#include "voice_first.hpp"

namespace ntk {
struct CleanupOptions { bool voice=true, hum=true, autoLevel=true; };
class CleanupFile {
    HANDLE value_=INVALID_HANDLE_VALUE;
public:
    explicit CleanupFile(HANDLE h):value_(h){}
    ~CleanupFile(){close();}
    CleanupFile(const CleanupFile&)=delete;
    CleanupFile& operator=(const CleanupFile&)=delete;
    explicit operator bool() const noexcept { return value_!=INVALID_HANDLE_VALUE; }
    HANDLE get() const noexcept{return value_;}
    void close() noexcept{if(*this){CloseHandle(value_);value_=INVALID_HANDLE_VALUE;}}
    bool read(void* bytes,DWORD n) const noexcept {
        DWORD got{};return ReadFile(value_,bytes,n,&got,nullptr) && got==n;
    }
    bool write(const void* bytes,DWORD n) const noexcept {
        DWORD wrote{};return WriteFile(value_,bytes,n,&wrote,nullptr) && wrote==n;
    }
};
// Deliberately accepts only a finished, exact-format WAV from this Recorder.
// Native capture closes and flushes before the separate optional copy starts.
inline bool createCleanedWav(const std::filesystem::path& original, const std::filesystem::path& target,
                             unsigned rate, std::uint32_t pcmBytes, CleanupOptions options) {
    if((rate!=44100&&rate!=48000)||!pcmBytes||pcmBytes%2||pcmBytes>MaxPcmBytes||original==target)return false;
    const auto expected=pcmHeader(rate,pcmBytes);
    CleanupFile in(CreateFileW(original.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_FLAG_SEQUENTIAL_SCAN,nullptr));
    LARGE_INTEGER length{};
    std::array<std::uint8_t,44> header{};
    if(!in||!GetFileSizeEx(in.get(),&length)||length.QuadPart!=static_cast<LONGLONG>(44ull+pcmBytes)
       ||!in.read(header.data(),44)||header!=expected)return false;
    auto partial=target; partial+=L".partial";
    CleanupFile out(CreateFileW(partial.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr));
    if(!out)return false;
    bool ok=out.write(expected.data(),44);
    SpeechCleanup cleanup; cleanup.reset(rate,options.hum,options.autoLevel);
    VoiceFirst voice; voice.reset(rate,options.voice);
    std::array<std::int16_t,4096> samples{};
    for(DWORD left=pcmBytes;ok&&left;){
        const auto n=std::min<DWORD>(left,static_cast<DWORD>(sizeof(samples)));
        ok=in.read(samples.data(),n);
        if(ok){
            cleanup.process(samples.data(),n/2u,options.hum,options.autoLevel);
            voice.process(samples.data(),n/2u,options.voice);
            ok=out.write(samples.data(),n);
        }
        left-=n;
    }
    if(ok)ok=FlushFileBuffers(out.get())!=FALSE;
    out.close();
    if(ok)ok=MoveFileExW(partial.c_str(),target.c_str(),MOVEFILE_WRITE_THROUGH)!=FALSE;
    if(!ok)DeleteFileW(partial.c_str());
    return ok;
}
}
