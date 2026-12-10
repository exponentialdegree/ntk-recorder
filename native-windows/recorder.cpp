#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <cwctype>
#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <mmsystem.h>
#include <mmddk.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cwchar>
#include <cwctype>
#include <filesystem>
#include <future>
#include <string>
#include <string_view>
#include <utility>
#include "wav_core.hpp"
#include "voice_first.hpp"
#include "studio_theme.hpp"
#include "speech_cleanup.hpp"
#include "cleaned_wave.hpp"
#include "generator_denoise.hpp"
#include "input_pause.hpp"
#include "level_desk_meter.hpp"
#include "live_copy.hpp"
#ifdef NTK_MP3_USE_LAME
#include "mp3_export.hpp"
#ifdef NTK_ENABLE_EXTRA_FORMATS
#include "aac_export.hpp"
#include "ogg_export.hpp"
#endif
#endif

#pragma comment(lib,"winmm.lib")
#pragma comment(lib,"comctl32.lib")
#pragma comment(lib,"comdlg32.lib")
#pragma comment(lib,"shell32.lib")
#pragma comment(lib,"ole32.lib")
#pragma comment(lib,"uuid.lib")
#pragma comment(lib,"user32.lib")
#pragma comment(lib,"gdi32.lib")
#pragma comment(lib,"advapi32.lib")

namespace fs = std::filesystem;
using byte = uint8_t;
constexpr wchar_t ClassName[] = L"NTKRecorderNativeWin32";
enum IDs { Record = 101, Pause, Stop, Settings, Mini, OpenFolder, Listen, MonitorLevel, RecordingLevel, VoicePreset, ThemeSelector, RecordPage, HumFilter, AutoLevel, SaveCleaned, PauseDisconnect, PauseSilence, SilenceWait, MeterStyle, MeterPalette, SaveLiveCopy, OutputFormat, Mp3Rate, LearnGenerator };

std::wstring displayTime(uint64_t frames, unsigned rate) {
    const auto seconds = (frames / std::max(1u, rate));
    wchar_t value[64]{};
    swprintf_s(value, L"%02llu:%02llu:%02llu", seconds / 3600, seconds / 60 % 60, seconds % 60);
    return value;
}

fs::path knownFolder(REFKNOWNFOLDERID key) {
    PWSTR absolute = nullptr;
    if (FAILED(SHGetKnownFolderPath(key, KF_FLAG_DEFAULT, nullptr, &absolute))) return {};
    fs::path path(absolute);
    CoTaskMemFree(absolute);
    return path;
}

std::wstring timeSuffix() {
    SYSTEMTIME now{}; GetLocalTime(&now);
    wchar_t value[32]{};
    swprintf_s(value, L"%04u%02u%02u-%02u%02u%02u", static_cast<unsigned>(now.wYear),
        static_cast<unsigned>(now.wMonth), static_cast<unsigned>(now.wDay),
        static_cast<unsigned>(now.wHour), static_cast<unsigned>(now.wMinute), static_cast<unsigned>(now.wSecond));
    return value;
}
std::wstring micError(MMRESULT error) {
    wchar_t message[MAXERRORLENGTH]{};
    if (waveInGetErrorTextW(error, message, MAXERRORLENGTH) == MMSYSERR_NOERROR) return message;
    return L"Windows audio error " + std::to_wstring(error);
}

std::wstring inputName(UINT id) {
    WAVEINCAPSW caps{};
    if (waveInGetDevCapsW(id,&caps,sizeof(caps)) != MMSYSERR_NOERROR || !caps.szPname[0])
        return L"Windows input";
    const std::wstring full(caps.szPname);
    if(full==L"Microsoft Sound Mapper")return L"Windows default input";
    std::wstring lower=full;
    for (auto& ch:lower) ch=static_cast<wchar_t>(std::towlower(ch));
    if (lower.find(L"line in")!=std::wstring::npos || lower.find(L"line-in")!=std::wstring::npos
            || lower.find(L"line input")!=std::wstring::npos) return L"Line In";
    if (lower.find(L"microphone")!=std::wstring::npos || lower.find(L"mic ")==0 || lower==L"mic") return L"Microphone";
    return full; // Do not guess from the signal or classify a generic audio interface as a mic.
}

// Match the original physical endpoint, never the current Windows default.
std::wstring inputInterface(HWAVEIN id) {
    DWORD bytes=0;
    if (waveInMessage(id,DRV_QUERYDEVICEINTERFACESIZE,reinterpret_cast<DWORD_PTR>(&bytes),0)!=MMSYSERR_NOERROR ||
        bytes<sizeof(wchar_t) || bytes>32768 || bytes%sizeof(wchar_t)) return {};
    std::wstring name(bytes/sizeof(wchar_t),L'\0');
    if (waveInMessage(id,DRV_QUERYDEVICEINTERFACE,reinterpret_cast<DWORD_PTR>(name.data()),bytes)!=MMSYSERR_NOERROR)
        return {};
    name.resize(std::wcslen(name.c_str()));
    return name;
}

// It uses only a Windows file HANDLE. No embedded browser, server, IPC or IP address.
class DiskTake {
    HANDLE file_ = INVALID_HANDLE_VALUE;
    uint32_t bytes_ = 0;
    unsigned rate_ = 48000;
    fs::path name_;

    bool write(const void* data, DWORD size) {
        DWORD wrote = 0;
        return WriteFile(file_, data, size, &wrote, nullptr) && wrote == size;
    }
    bool seek(uint32_t at) {
        LARGE_INTEGER position{};
        position.QuadPart = at;
        return SetFilePointerEx(file_, position, nullptr, FILE_BEGIN) != FALSE;
    }
    bool header(uint32_t size) {
        const auto bytes = ntk::pcmHeader(rate_, size);
        return seek(0) && write(bytes.data(), static_cast<DWORD>(bytes.size()));
    }
public:
    DiskTake() = default;
    DiskTake(const DiskTake&) = delete;
    DiskTake& operator=(const DiskTake&) = delete;
    ~DiskTake() { finish(); }
    const fs::path& name() const { return name_; }
    uint32_t size() const { return bytes_; }

    bool start(const fs::path& folder, std::wstring_view label, unsigned rate) {
        if (file_ != INVALID_HANDLE_VALUE) return false;
        std::error_code error;
        fs::create_directories(folder, error);
        if (error) return false;
        rate_ = rate;
        bytes_ = 0;
        const auto stamp = timeSuffix();
        for (unsigned i = 0; i < 12; ++i) {
            GUID guid{};
            if (FAILED(CoCreateGuid(&guid))) return false;
            wchar_t suffix[12]{};
            swprintf_s(suffix, L"%08lx", guid.Data1);
            name_ = folder / (ntk::takePrefix(label) + L"_" + stamp + L"_" + suffix + L".wav");
            file_ = CreateFileW(name_.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file_ != INVALID_HANDLE_VALUE) {
                if (header(0) && FlushFileBuffers(file_)) return true;
                finish();
                return false;
            }
            if (GetLastError() != ERROR_FILE_EXISTS && GetLastError() != ERROR_ALREADY_EXISTS) return false;
        }
        return false;
    }

    bool startExact(const fs::path& path,unsigned rate) {
        if (file_!=INVALID_HANDLE_VALUE) return false;
        rate_=rate;bytes_=0;name_=path;
        file_=CreateFileW(path.c_str(),GENERIC_WRITE,FILE_SHARE_READ,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
        if(file_==INVALID_HANDLE_VALUE)return false;
        if(header(0)&&FlushFileBuffers(file_))return true;
        finish();return false;
    }

    bool append(const void* data, uint32_t length) {
        if (file_ == INVALID_HANDLE_VALUE || length % 2 || length > ntk::MaxPcmBytes - bytes_) return false;
        if (!length) return true;
        const uint32_t end = bytes_ + length;
        if (!seek(44u + bytes_) || !write(data, length) || !header(end)) return false;
        // Update the in-memory count only after both PCM and the RIFF length are written.
        const bool flush = bytes_ / (2u * rate_) != end / (2u * rate_);
        bytes_ = end;
        return !flush || FlushFileBuffers(file_) != FALSE;
    }

    bool finish() {
        if (file_ == INVALID_HANDLE_VALUE) return true;
        const bool ok = header(bytes_) && seek(44u + bytes_) && SetEndOfFile(file_) && FlushFileBuffers(file_);
        CloseHandle(file_);
        file_ = INVALID_HANDLE_VALUE;
        return ok;
    }
};

class LiveCleanTake {
    ntk::GeneratorDenoise denoise_;
    ntk::VoiceFirst voice_;
    ntk::SpeechCleanup cleanup_;
    DiskTake disk_;
    std::array<std::int16_t,ntk::ChunkSamples> pcm_{};
    std::size_t front_=0, controlPosition_=0;
    std::array<unsigned char,ntk::GeneratorDenoise::FFTSize> controls_{};
    std::array<unsigned char,ntk::ChunkSamples> activeControls_{};
    static unsigned char mask(ntk::CleanupOptions o) noexcept {
        return static_cast<unsigned char>((o.voice?1u:0u)|(o.hum?2u:0u)|(o.autoLevel?4u:0u));
    }
    bool open_=false, failed_=false;
public:
    bool start(const fs::path& raw,unsigned rate,bool reuse) {
        resetFilters(rate,reuse);
        // A visible recovery file would be easily mistaken for the unfiltered WAV.
        // Keep the independently playable intermediate in a clearly named subfolder.
        const auto folder=raw.parent_path()/L"Live cleanup recovery";
        std::error_code err;
        fs::create_directories(folder,err);
        open_=!err&&disk_.startExact(folder/(raw.stem().wstring()+L"-Clean.wav"),rate);
        failed_=!open_;
        return open_;
    }
    void resetFilters(unsigned rate,bool reuse) {
        denoise_.reset(rate,reuse);
        cleanup_.reset(rate,false,false); voice_.reset(rate,false);
        front_=denoise_.latencySamples();
        controlPosition_=0;controls_.fill(0);
    }
    bool trained() const noexcept { return denoise_.trained(); }
    bool learning() const noexcept { return denoise_.learning(); }
    void learn() noexcept { denoise_.startLearning(); }
    void calibrate(const std::int16_t* input,unsigned n) {
        if(n>pcm_.size())return;
        std::copy_n(input,n,pcm_.data());
        denoise_.processAligned(pcm_.data(),n,true);
    }
    bool open() const noexcept {return open_&&!failed_;}
    bool failed() const noexcept {return failed_;}
    const DiskTake& disk() const noexcept {return disk_;}
    const std::int16_t* samples() const noexcept {return pcm_.data();}
    unsigned put(const std::int16_t* input,unsigned n,ntk::CleanupOptions options) {
        if(!open()||n>pcm_.size())return 0;
        if(input) std::copy_n(input,n,pcm_.begin()); else std::fill_n(pcm_.begin(),n,0);
        const auto control=mask(options);
        for(unsigned i=0;i<n;++i){
            activeControls_[i]=controls_[controlPosition_];
            controls_[controlPosition_]=control;
            if(++controlPosition_==controls_.size())controlPosition_=0;
        }
        // The filter switch rides the same delay as its PCM, so an On press
        // cannot clean an earlier recorded portion stored in the FIFO.
        for(unsigned i=0;i<n;){
            unsigned j=i+1;
            const auto state=activeControls_[i];
            while(j<n&&activeControls_[j]==state)++j;
            auto* segment=pcm_.data()+i;
            denoise_.processAligned(segment,j-i,(state&2)!=0);
            cleanup_.process(segment,j-i,(state&2)!=0,(state&4)!=0);
            voice_.process(segment,j-i,(state&1)!=0);
            i=j;
        }
        const auto skip=(std::min)(front_,static_cast<std::size_t>(n));
        front_-=skip;
        const auto audible=n-static_cast<unsigned>(skip);
        if(!audible)return 0;
        if(skip)std::move(pcm_.begin()+skip,pcm_.begin()+n,pcm_.begin());
        if(!disk_.append(pcm_.data(),audible*2u)){failed_=true;return 0;}
        return audible;
    }
    bool finish(ntk::CleanupOptions options) {
        if(!open_)return false;
        const auto needed=denoise_.latencySamples();
        for(std::size_t n=0;!failed_&&n<needed;){
            const auto frames=static_cast<unsigned>((std::min)(pcm_.size(),needed-n));
            put(nullptr,frames,options);n+=frames;
        }
        open_=false;
        return disk_.finish()&&!failed_;
    }
};
class MonitorOutput {
    struct Block {
        WAVEHDR header{};
        std::array<int16_t, ntk::ChunkSamples> pcm{};
        bool prepared = false;
    };
    std::array<Block, ntk::MonitorBufferCount> pool_{};
    HWAVEOUT output_ = nullptr;
    ntk::VoiceFirst voice_;
    ntk::SpeechCleanup cleanup_;
public:
    MonitorOutput() = default;
    MonitorOutput(const MonitorOutput&) = delete;
    MonitorOutput& operator=(const MonitorOutput&) = delete;
    ~MonitorOutput() { close(); }

    void close() {
        if (!output_) return;
        if (waveOutReset(output_) != MMSYSERR_NOERROR) return;
        for (auto& block : pool_) if (block.prepared) {
            if (waveOutUnprepareHeader(output_,&block.header,sizeof(WAVEHDR)) != MMSYSERR_NOERROR) return;
            block.prepared = false;
        }
        if (waveOutClose(output_) == MMSYSERR_NOERROR) output_ = nullptr;
    }
    bool open(unsigned rate) {
        close();
        if (output_) return false;
        voice_.reset(rate, false);
        cleanup_.reset(rate, false, false);
        WAVEFORMATEX format{};
        format.wFormatTag=WAVE_FORMAT_PCM; format.nChannels=1; format.nSamplesPerSec=rate;
        format.nAvgBytesPerSec=rate*2u; format.nBlockAlign=2; format.wBitsPerSample=16;
        if (waveOutOpen(&output_,WAVE_MAPPER,&format,0,0,CALLBACK_NULL) != MMSYSERR_NOERROR) {
            output_ = nullptr; return false;
        }
        for (auto& block : pool_) {
            block.header = WAVEHDR{};
            block.header.lpData = reinterpret_cast<LPSTR>(block.pcm.data());
            block.header.dwBufferLength = sizeof(block.pcm);
            if (waveOutPrepareHeader(output_,&block.header,sizeof(WAVEHDR)) != MMSYSERR_NOERROR) {
                close(); return false;
            }
            block.prepared = true;
        }
        return true;
    }
    bool offer(const int16_t* source, unsigned count, unsigned gain, bool voiceFirst, bool humFilter, bool autoLevel, bool precleaned=false) {
        if (!output_) return false;
        if (!count || !gain) return true;
        for (auto& block : pool_) {
            if (!block.prepared || (block.header.dwFlags & WHDR_INQUEUE)) continue;
            const unsigned n = std::min(count,ntk::ChunkSamples);
            std::copy_n(source,n,block.pcm.begin());
            if(!precleaned) {
                cleanup_.process(block.pcm.data(),n,humFilter,autoLevel);
                voice_.process(block.pcm.data(),n,voiceFirst);
            }
            for (unsigned i=0; i<n; ++i) block.pcm[i]=ntk::monitorSample(block.pcm[i],gain);
            block.header.dwBufferLength=n*sizeof(int16_t);
            return waveOutWrite(output_,&block.header,sizeof(WAVEHDR))==MMSYSERR_NOERROR;
        }
        // Drop only the monitoring copy rather than queuing stale audio or blocking the recording.
        return true;
    }
};

class Recorder {
    enum class State { Idle, Running, Paused, Ending };
    struct Chunk {
        WAVEHDR header{};
        std::array<int16_t, ntk::ChunkSamples> samples{};
        bool prepared = false;
        bool queued = false;
    };
    HWND window_ = nullptr, brand_ = nullptr, title_ = nullptr, subtitle_ = nullptr, meter_ = nullptr, elapsed_ = nullptr,
         stateLabel_ = nullptr, status_ = nullptr, folderLabel_ = nullptr, record_ = nullptr, pause_ = nullptr, stop_ = nullptr,
         settings_ = nullptr, miniButton_ = nullptr, folderButton_ = nullptr, label_ = nullptr, name_ = nullptr,
         inputLabel_ = nullptr, input_ = nullptr, listen_ = nullptr, gainLabel_ = nullptr, gain_ = nullptr, warning_ = nullptr,
         recordingLabel_ = nullptr, recordingGainWidget_ = nullptr, clippingLabel_ = nullptr,
         voiceButton_ = nullptr, themeButton_ = nullptr, recordPage_ = nullptr, visualLabel_ = nullptr,
         formatLabel_ = nullptr, humButton_ = nullptr, levelButton_ = nullptr, cleanedButton_ = nullptr;
    HWND pauseDisconnectButton_=nullptr, pauseSilenceButton_=nullptr, silenceWaitButton_=nullptr;
    ntk::InputPauseGate gate_;
    ntk::InputPauseGate::Options pauseOptions_;
    std::wstring originalInterface_;
    bool drainingInput_=false;
    ULONGLONG retryInputAt_=0;
    unsigned gapCount_=0;
    HWND meterStyleButton_=nullptr, meterPaletteButton_=nullptr, liveCopyButton_=nullptr;
    std::future<bool> snapshot_;
    bool choosingSnapshot_=false;
    ntk::level_desk::Mode meterMode_=ntk::level_desk::Mode::StudioBar;
    ntk::level_desk::Palette meterPalette_=ntk::level_desk::Palette::Gold;
    float livePeak_=0;
    ntk::Theme theme_ = ntk::Theme::System;
    ntk::Palette colors_{};
    HBRUSH panelBrush_=nullptr,inputBrush_=nullptr,canvasBrush_=nullptr;
    bool dark_ = false, contrast_ = false, paletteReady_ = false, voiceFirst_ = true, humFilter_ = true, autoLevel_ = true;
    RECT tray_{}, graph_{}, footer_{}, sidebar_{};

    unsigned themeTick_ = 0;
#ifdef NTK_MP3_USE_LAME
    enum class AudioFormat : unsigned { Wav, Mp3, Aac, Ogg };
    inline static constexpr const wchar_t* formatLabels_[]{L"WAV only",L"MP3 + WAV",L"AAC (.m4a) + WAV",L"Ogg Vorbis + WAV"};
    inline static constexpr const wchar_t* qualityLabels_[]{L"Compact",L"Standard",L"High"};
    std::future<ntk::Mp3ExportResult> audioFuture_;
    HWND formatButton_=nullptr,rateButton_=nullptr;
    unsigned mp3Bitrate_=ntk::kDefaultMp3Kbps;
#ifdef NTK_ENABLE_EXTRA_FORMATS
    unsigned aacBitrate_=ntk::kDefaultAacKbps;
    ntk::OggQuality oggQuality_=ntk::kDefaultOggQuality;
#endif
    AudioFormat outputFormat_=AudioFormat::Mp3;
    void showFormatChoices() {
        SetWindowTextW(formatButton_,(std::wstring(L"Save: ")+formatLabels_[static_cast<unsigned>(outputFormat_)]).c_str());
        std::wstring quality;
        switch(outputFormat_) {
            case AudioFormat::Wav: quality=L"WAV uses sample rate";break;
            case AudioFormat::Mp3: quality=L"MP3: "+std::to_wstring(mp3Bitrate_)+L" kbps";break;
#ifdef NTK_ENABLE_EXTRA_FORMATS
            case AudioFormat::Aac: quality=L"AAC: "+std::to_wstring(aacBitrate_)+L" kbps";break;
            case AudioFormat::Ogg: quality=std::wstring(L"Ogg: ")+qualityLabels_[static_cast<unsigned>(oggQuality_)];break;
#else
            default: break;
#endif
        }
        SetWindowTextW(rateButton_,quality.c_str());
        InvalidateRect(formatButton_,nullptr,TRUE);
        InvalidateRect(rateButton_,nullptr,TRUE);
    }
#endif
    bool exportsPending() const {
#ifdef NTK_MP3_USE_LAME
        return audioFuture_.valid();
#else
        return false;
#endif
    }
    bool saveCleaned_=true, cleaningTake_=false, calibrating_=false, calibrationReady_=false;
    HWND learnGenerator_=nullptr;
    std::wstring calibrationInput_;
    unsigned calibrationRate_=0;
    ULONGLONG calibrationDeadline_=0;
    ntk::CleanupOptions cleanupOptions() const {return {saveCleaned_&&voiceFirst_,saveCleaned_&&humFilter_,saveCleaned_&&autoLevel_};}
    void showGeneratorButton() {
        SetWindowTextW(learnGenerator_,liveClean_.learning()?L"Listening for hum...":
            liveClean_.trained()?L"Relearn generator":L"Learn generator hum");
        InvalidateRect(learnGenerator_,nullptr,TRUE);
    }
    const DiskTake& snapshotSource() const {
        return cleaningTake_&&liveClean_.open()?liveClean_.disk():take_;
    }
    HFONT headingFont_ = nullptr, normalFont_ = nullptr, clockFont_ = nullptr;
    State state_ = State::Idle;
    HWAVEIN device_ = nullptr;
    unsigned rate_ = 48000;
    std::wstring currentInput_;
    std::wstring fullStatus_ = L"Ready. Click Record to start.";
    std::wstring miniStatus_ = L"Ready to record.";
    bool closeAfterStop_ = false, settingsOpen_ = false, mini_ = false, writeFailed_ = false;
    unsigned pending_ = 0, monitorGain_ = 35, recordingGain_ = 100, clipHold_ = 0;
    bool listenRequested_ = false;
    MonitorOutput monitor_;
    int peak_ = 0;
    RECT restore_{};
    DiskTake take_;
    LiveCleanTake liveClean_;
    std::array<Chunk, 8> chunks_{};
    fs::path folder_;

    void refreshTheme(bool force = false) {
        HIGHCONTRASTW hc{}; hc.cbSize=sizeof(hc);
        const bool high = SystemParametersInfoW(SPI_GETHIGHCONTRAST,sizeof(hc),&hc,0) && (hc.dwFlags & HCF_HIGHCONTRASTON);
        const bool dark = !high && (theme_ == ntk::Theme::Dark || (theme_ == ntk::Theme::System && ntk::systemDark()));
        if (!force && paletteReady_ && dark == dark_ && high == contrast_) return;
        dark_ = dark; contrast_ = high; paletteReady_ = true;
        colors_ = ntk::palette(dark_,contrast_);
        if (panelBrush_) DeleteObject(panelBrush_);
        if (inputBrush_) DeleteObject(inputBrush_);
        if (canvasBrush_) DeleteObject(canvasBrush_);
        panelBrush_=CreateSolidBrush(colors_.panel);inputBrush_=CreateSolidBrush(colors_.inset);
        canvasBrush_=CreateSolidBrush(colors_.canvas);
        ntk::updateCaption(window_,dark_);
        if (themeButton_) SetWindowTextW(themeButton_,theme_ == ntk::Theme::System ? L"Theme: System" : theme_ == ntk::Theme::Light ? L"Theme: Light" : L"Theme: Dark");
        for (HWND h=GetWindow(window_,GW_CHILD);h;h=GetWindow(h,GW_HWNDNEXT)) InvalidateRect(h,nullptr,TRUE);
        InvalidateRect(window_,nullptr,TRUE);
    }
    void paintStudio(HDC dc) const {
        RECT r{}; GetClientRect(window_,&r);
        ntk::rectangle(dc,r,colors_.canvas);
        if (!mini_) {
            RECT head{0,0,r.right,64}; ntk::rectangle(dc,head,colors_.panel);
            if (sidebar_.right > sidebar_.left) ntk::rectangle(dc,sidebar_,colors_.inset);
        }
        ntk::roundBox(dc,tray_,22,colors_.panel,colors_.line);
        if (footer_.right > footer_.left) ntk::roundBox(dc,footer_,16,colors_.panel,colors_.line);
        if(graph_.right>graph_.left) {
            const auto old=SelectObject(dc,normalFont_);
            ntk::level_desk::Draw(dc,graph_,livePeak_,meterMode_,meterPalette_,dark_,
                (state_==State::Running||state_==State::Paused)&&!gate_.inputMissing(),clipHold_!=0);
            SelectObject(dc,old);
        }
    }
    bool drawButton(const DRAWITEMSTRUCT& d) const {
        if (d.CtlType != ODT_BUTTON) return false;
        const auto id=d.CtlID;
        const bool disabled=(d.itemState&ODS_DISABLED)!=0;
        const bool isRecord=(id==Record || id==Stop) && !disabled;
        const bool active=!disabled && ((id==VoicePreset && voiceFirst_) || (id==Listen && listenRequested_) ||
            (id==Settings && settingsOpen_) || (id==RecordPage && !settingsOpen_) || (id==HumFilter && humFilter_) || (id==AutoLevel && autoLevel_) || (id==SaveCleaned && saveCleaned_));
        auto bg=isRecord ? colors_.coral : active ? colors_.mint : colors_.inset;
        if (d.itemState&ODS_SELECTED) bg=colors_.line;
        auto fg=(d.itemState&ODS_SELECTED) ? colors_.ink : isRecord ? colors_.coralInk : active ? colors_.mintInk : disabled ? colors_.muted : colors_.ink;
        RECT r=d.rcItem;
        ntk::rectangle(d.hDC,r,colors_.panel);
        ntk::roundBox(d.hDC,r,10,bg,isRecord||active ? bg : colors_.line);
        wchar_t caption[100]{}; GetWindowTextW(d.hwndItem,caption,100);
        SetBkMode(d.hDC,TRANSPARENT); SetTextColor(d.hDC,fg);
        const auto old=SelectObject(d.hDC,normalFont_);
        DrawTextW(d.hDC,caption,-1,&r,DT_CENTER|DT_VCENTER|DT_SINGLELINE|DT_END_ELLIPSIS|DT_NOPREFIX);
        SelectObject(d.hDC,old);
        if (d.itemState&ODS_FOCUS) { InflateRect(&r,-4,-4); DrawFocusRect(d.hDC,&r); }
        return true;
    }
    void showStatus() const {
        SetWindowTextW(status_, (mini_ ? miniStatus_ : fullStatus_).c_str());
    }
    void status(const std::wstring& message, const std::wstring& compact = {}) {
        fullStatus_ = message;
        miniStatus_ = compact.empty() ? message : compact;
        showStatus();
    }
    void updateState() {
        const bool idle = state_ == State::Idle && !exportsPending();
        EnableWindow(record_, idle && !folder_.empty());
        EnableWindow(name_, idle);
        EnableWindow(input_, idle);
        EnableWindow(cleanedButton_,!calibrating_&&(idle||(state_==State::Running||state_==State::Paused)&&liveClean_.open()));
        EnableWindow(learnGenerator_,idle||(state_==State::Running&&liveClean_.open()));
#ifdef NTK_MP3_USE_LAME
        EnableWindow(formatButton_,idle);EnableWindow(rateButton_,idle&&outputFormat_!=AudioFormat::Wav);
#endif
        for(auto h:{pauseDisconnectButton_,pauseSilenceButton_,silenceWaitButton_})EnableWindow(h,idle);
        EnableWindow(pause_, !calibrating_&&(state_ == State::Running || state_ == State::Paused));
        EnableWindow(stop_, state_ == State::Running || state_ == State::Paused);
        SetWindowTextW(pause_, state_ == State::Paused ? L"Resume" : L"Pause");
        const auto ps=gate_.state();
        const bool taking=state_==State::Running||state_==State::Paused;
        const bool waiting=ps==ntk::InputPauseGate::State::AutoSilence||ps==ntk::InputPauseGate::State::AutoDisconnect;
        SetWindowTextW(pause_,taking&&!gate_.shouldWrite()?L"Resume":L"Pause");
        auto caption = std::wstring(!taking?(state_==State::Ending||exportsPending()?L"Saving":L"Standby")
            : ps==ntk::InputPauseGate::State::Manual ? L"Paused manually"
            : waiting ? L"Waiting for input" : gate_.inputMissing() ? L"Signal lost" : L"Recording");
        if(calibrating_&&taking)caption=L"Learning generator";
        if (taking&&!currentInput_.empty()) {
            if (!mini_) caption=currentInput_+L"  |  "+caption;
            else {
                auto inputKind=currentInput_;
                std::transform(inputKind.begin(),inputKind.end(),inputKind.begin(),
                    [](wchar_t ch){ return static_cast<wchar_t>(std::towlower(ch)); });
                if (inputKind.find(L"line in")!=std::wstring::npos||inputKind.find(L"line-in")!=std::wstring::npos||
                    inputKind.find(L"line (")!=std::wstring::npos) caption+=L" | Line In";
                else if (inputKind.find(L"microphone")!=std::wstring::npos||
                         inputKind.find(L"mic (")!=std::wstring::npos) caption+=L" | Microphone";
                else caption+=L" | "+currentInput_;
            }
        }
        SetWindowTextW(stateLabel_,caption.c_str());
    }
    HWND widget(const wchar_t* cls, const wchar_t* text, DWORD style, int id = 0, HFONT font = nullptr, DWORD ex = 0) {
        auto child = CreateWindowExW(ex, cls, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 1, 1, window_,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
        if (child) SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(font ? font : normalFont_), TRUE);
        return child;
    }
    void monitorUnavailable() {
        listenRequested_ = false;
        SetWindowTextW(listen_,L"Headphones: Off");
        InvalidateRect(listen_,nullptr,TRUE);
        monitor_.close();
        status(L"Monitoring is unavailable on the default Windows output. Disk recording continues.", L"Monitor unavailable. Still recording.");
    }
    void toggleListening() {
        listenRequested_ = !listenRequested_;
        SetWindowTextW(listen_,listenRequested_?L"Headphones: On":L"Headphones: Off");
        InvalidateRect(listen_,nullptr,TRUE);
        if (!listenRequested_) monitor_.close();
        else if (state_ == State::Running && !monitor_.open(rate_)) monitorUnavailable();
    }
    void readMonitorVolume() {
        monitorGain_ = static_cast<unsigned>(SendMessageW(gain_,TBM_GETPOS,0,0));
        SetWindowTextW(gainLabel_,(L"Headphone volume " + std::to_wstring(monitorGain_) + L"%").c_str());
    }
    void readRecordingLevel() {
        recordingGain_ = static_cast<unsigned>(SendMessageW(recordingGainWidget_,TBM_GETPOS,0,0));
        SetWindowTextW(recordingLabel_,(L"Recording level " + std::to_wstring(recordingGain_) + L"%").c_str());
    }
    void finishIfReady() {
        if (state_ != State::Ending || pending_) return;
        if (device_) {
            for (auto& c : chunks_) if (c.prepared) {
                if (waveInUnprepareHeader(device_, &c.header, sizeof(c.header)) != MMSYSERR_NOERROR) return;
                c.prepared = false;
            }
            if (waveInClose(device_) != MMSYSERR_NOERROR) return;
            device_ = nullptr;
        }
        monitor_.close();
        if(calibrating_){
            calibrating_=false;
            state_=State::Idle;
            if(!calibrationReady_)liveClean_.resetFilters(rate_,true);
            status(calibrationReady_?L"Generator profile ready. Press Record when ready.":L"Calibration ended without a new profile.",
                calibrationReady_?L"Hum profile ready.":L"No new hum profile.");
            showGeneratorButton();updateState();
            if(closeAfterStop_)DestroyWindow(window_);
            return;
        }
        const bool safe = take_.finish();
        const bool cleanValid=cleaningTake_&&liveClean_.finish(cleanupOptions())&&liveClean_.disk().size()==take_.size();
        if (!take_.name().empty()) status(
            !safe || writeFailed_ ? L"Recording interrupted. Check the recording folder." :
            !take_.size() ? L"No audio received. The WAV is empty." :
            cleaningTake_&&!cleanValid ? L"Cleanup stopped. Original WAV kept; no cleaned export." :
            L"Saved original WAV: " + take_.name().filename().wstring(),
            !safe || writeFailed_ ? L"Recording interrupted. Check folder." :
            !take_.size() ? L"No audio received. WAV is empty." :
            cleaningTake_&&!cleanValid ? L"Cleanup stopped. Raw WAV kept." :
            L"Original WAV saved."
        );
        state_ = State::Idle;
#ifdef NTK_MP3_USE_LAME
        if(safe&&!writeFailed_&&take_.size()&&(!cleaningTake_||cleanValid)&&outputFormat_!=AudioFormat::Wav) {
            const auto source=cleanValid?liveClean_.disk().name():take_.name();
            const auto format=outputFormat_;
            auto dest=take_.name();dest.replace_extension(format==AudioFormat::Mp3?L".mp3":format==AudioFormat::Aac?L".m4a":L".ogg");
            try {
                audioFuture_=std::async(std::launch::async,[source,dest,format,removeScratch=cleanValid,mp3=mp3Bitrate_
#ifdef NTK_ENABLE_EXTRA_FORMATS
                    ,aac=aacBitrate_,ogg=oggQuality_
#endif
                    ]{
                    try {
                        ntk::Mp3ExportResult result{false,{}};
                        if(format==AudioFormat::Mp3)result=ntk::exportMp3(source.wstring(),dest.wstring(),mp3);
#ifdef NTK_ENABLE_EXTRA_FORMATS
                        else if(format==AudioFormat::Ogg)result=ntk::exportOgg(source.wstring(),dest.wstring(),ogg);
                        else {const auto r=ntk::exportAac(source.wstring(),dest.wstring(),aac);result={r.ok,r.error};}
#endif
                        if(result.ok&&removeScratch)DeleteFileW(source.c_str());
                        if(!result.ok&&removeScratch)result.error+=L" Clean WAV is in Live cleanup recovery.";
                        return result;
                    } catch(...){return ntk::Mp3ExportResult{false,L"Export failed. The original WAV was kept."};}
                });
                status(cleanValid?L"Original WAV saved. Encoding the live-cleaned track.":L"Original WAV saved. Cleanup was off.",
                    cleanValid?L"Raw WAV saved. Encoding clean audio...":L"Raw WAV saved. Cleanup was off.");
            } catch(...) {status(L"Could not start export. The WAV files were kept.");}
        }
#endif
        cleaningTake_=false;
        showGeneratorButton();
        updateState();
        if (closeAfterStop_ && !exportsPending()) DestroyWindow(window_);
    }
    void stop() {
        if (state_ == State::Ending || state_ == State::Idle) return;
        state_ = State::Ending;
        monitor_.close();
        updateState();
        if (device_ && waveInReset(device_) != MMSYSERR_NOERROR) {
            status(L"Windows could not stop the microphone yet. Waiting for its audio packets.");
        }
        finishIfReady();
    }
    void logGap(const char* event) {
        auto path=take_.name(); if(path.empty())return;
        path.replace_extension(L".input-events.csv");
        ntk::CleanupFile f(CreateFileW(path.c_str(),FILE_APPEND_DATA,FILE_SHARE_READ,nullptr,OPEN_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr));
        LARGE_INTEGER size{};
        if(!f||!GetFileSizeEx(f.get(),&size))return;
        if(size.QuadPart==0) {
            const std::string header="position_frames,sample_rate,event\r\n";
            if(!f.write(header.data(),static_cast<DWORD>(header.size())))return;
        }
        const auto record=std::to_string(take_.size()/2u)+","+std::to_string(rate_)+","+event+"\r\n";
        if(f.write(record.data(),static_cast<DWORD>(record.size())))FlushFileBuffers(f.get());
    }
    void saveSnapshot() {
        const auto& source=snapshotSource();
        if(calibrating_||choosingSnapshot_||snapshot_.valid()||!source.size()||(state_!=State::Running&&state_!=State::Paused)) return;
        const auto original=source.name();
        const auto bytes=source.size(), rate=rate_;
        auto suggestion=original.stem().wstring()+L"-Live.wav";
        std::array<wchar_t,32768> filename{};
        std::copy(suggestion.begin(),suggestion.end(),filename.begin());
        OPENFILENAMEW opts{};
        opts.lStructSize=sizeof(opts);opts.hwndOwner=window_;opts.lpstrFile=filename.data();opts.nMaxFile=static_cast<DWORD>(filename.size());
        opts.lpstrFilter=L"WAV audio (*.wav)\0*.wav\0\0";opts.lpstrDefExt=L"wav";
        const auto initial=original.parent_path();opts.lpstrInitialDir=initial.c_str();
        opts.Flags=OFN_PATHMUSTEXIST|OFN_NOCHANGEDIR;
        choosingSnapshot_=true;const auto ok=GetSaveFileNameW(&opts);choosingSnapshot_=false;
        if(!ok||(state_!=State::Running&&state_!=State::Paused)||snapshotSource().name()!=original)return;
        try {
            snapshot_=std::async(std::launch::async,[original,target=fs::path(filename.data()),rate,bytes]{
                try{return ntk::liveCopy(original,target,rate,bytes);}catch(...){return false;}
            });
            status(L"Saving a live copy. Your take stays open.");
        } catch(...) {status(L"Could not start the live copy. Your take is unchanged.");}
    }
    void gateEvents(ntk::InputPauseGate::Events flags) {
        using G=ntk::InputPauseGate;
        if (flags & G::InputLost) {
            ++gapCount_;
            logGap("input_lost");
            status(L"Input gap "+std::to_wstring(gapCount_)+L" at "+displayTime(take_.size()/2u,rate_)+L". Waiting for the original device.",
                L"Signal gap "+std::to_wstring(gapCount_)+L". Waiting for input.");
        } else if (flags & G::SilenceBegan) {
            logGap("silence_began");
            status(gate_.shouldWrite()?L"Input is silent. The current take is still recording."
                :L"Auto Pause: waiting for the sound to return.");
        }
        if(flags&G::InputRestored)logGap("input_restored");
        if(flags&G::SilenceEnded)logGap("silence_ended");
        if (flags & (G::InputRestored|G::AutoResumed|G::SilenceEnded))
            status(gate_.shouldWrite()?L"Input restored. Continuing the same take.":L"Input restored. Still paused.");
        if (flags) updateState();
    }
    void disconnectInput(ULONGLONG now) {
        gateEvents(gate_.inputLost(now));
        if (device_&&!drainingInput_) { drainingInput_=true; waveInReset(device_); }
        retryInputAt_=now+1000;
    }
    bool setupBuffers() {
        for(auto& c:chunks_) {
            c.header=WAVEHDR{};
            c.header.lpData=reinterpret_cast<LPSTR>(c.samples.data());
            c.header.dwBufferLength=sizeof(c.samples);
            if(waveInPrepareHeader(device_,&c.header,sizeof(c.header))!=MMSYSERR_NOERROR) return false;
            c.prepared=true;
            if(waveInAddBuffer(device_,&c.header,sizeof(c.header))!=MMSYSERR_NOERROR) return false;
            c.queued=true; ++pending_;
        }
        return waveInStart(device_)==MMSYSERR_NOERROR;
    }
    void retryInput(ULONGLONG now) {
        if (state_!=State::Running&&state_!=State::Paused) return;
        if (drainingInput_&&device_&&!pending_) {
            for(auto& c:chunks_) if(c.prepared) {
                if(waveInUnprepareHeader(device_,&c.header,sizeof(c.header))!=MMSYSERR_NOERROR) return;
                c.prepared=false;
            }
            if(waveInClose(device_)!=MMSYSERR_NOERROR) return;
            device_=nullptr; drainingInput_=false;
        }
        if (device_||originalInterface_.empty()||now<retryInputAt_) return;
        retryInputAt_=now+1000;
        for(UINT id=0;id<waveInGetNumDevs();++id) {
            if(inputInterface(reinterpret_cast<HWAVEIN>(static_cast<UINT_PTR>(id)))!=originalInterface_) continue;
            WAVEFORMATEX spec{WAVE_FORMAT_PCM,1,rate_,rate_*2,2,16,0};
            if(waveInOpen(&device_,id,&spec,reinterpret_cast<DWORD_PTR>(window_),0,CALLBACK_WINDOW)!=MMSYSERR_NOERROR) {device_=nullptr;return;}
            if(inputInterface(device_)!=originalInterface_||!setupBuffers()) {disconnectInput(now);return;}
            gate_.inputRestored(now);
            return;
        }
    }
    void capture(WPARAM input, WAVEHDR* header) {
        if (!device_ || reinterpret_cast<HWAVEIN>(input) != device_ || !header) return;
        auto iter = std::find_if(chunks_.begin(), chunks_.end(), [header](auto const& c) { return &c.header == header; });
        if (iter == chunks_.end() || !iter->queued || !(header->dwFlags & WHDR_DONE)) return;
        iter->queued = false;
        --pending_;
        const auto length = std::min<DWORD>(header->dwBytesRecorded, header->dwBufferLength) & ~1u;
        const bool taking=state_==State::Running||state_==State::Paused;
        const auto now=GetTickCount64();
        if(calibrating_){
            if(length&&taking&&!drainingInput_){
                for(unsigned i=0;i<length/2u;++i){
                    peak_=(std::max)(peak_,std::abs(static_cast<int>(iter->samples[i])));
                    iter->samples[i]=ntk::recordingSample(iter->samples[i],recordingGain_).value;
                }
                liveClean_.calibrate(iter->samples.data(),length/2u);
                if(!liveClean_.learning()){
                    calibrationReady_=liveClean_.trained();
                    stop();return;
                }
            }
            if(taking&&!drainingInput_){
                header->dwBytesRecorded=0;
                if(waveInAddBuffer(device_,header,sizeof(WAVEHDR))==MMSYSERR_NOERROR){
                    iter->queued=true;++pending_;
                }else stop();
            }
            finishIfReady();return;
        }
        if(length&&taking&&!drainingInput_) {
            int raw=0;
            for(unsigned i=0;i<length/2u;++i) raw=(std::max)(raw,std::abs(static_cast<int>(iter->samples[i])));
            gateEvents(gate_.observeSignal(now,raw?20.0*std::log10(raw/32768.0):-120.0));
            peak_=(std::max)(peak_,raw);
        }
        if (length && !writeFailed_ && !drainingInput_ &&
            (state_==State::Ending ? gate_.mayWriteBuffer() : taking&&gate_.mayWriteBuffer())) {
            for (unsigned i = 0; i < length / 2u; ++i) {
                const auto edited = ntk::recordingSample(iter->samples[i],recordingGain_);
                iter->samples[i] = edited.value;
                if (edited.clipping) clipHold_ = 12;
            }
            if (!take_.append(iter->samples.data(), length)) {
                writeFailed_ = true;
                status(L"Disk write stopped. Previously written WAV audio is kept if possible.");
                stop();
            } else {
                for (unsigned i = 0; i < length / 2u; ++i)
                    peak_ = std::max(peak_, std::abs(static_cast<int>(iter->samples[i])));
                SetWindowTextW(elapsed_, displayTime(take_.size() / 2u, rate_).c_str());
                unsigned rendered=0;
                if(cleaningTake_&&liveClean_.open()) {
                    const bool learning=liveClean_.learning();
                    rendered=liveClean_.put(iter->samples.data(),length/2u,cleanupOptions());
                    if(liveClean_.failed()) status(L"Clean track stopped writing. Original WAV is still recording.");
                    else if(learning&&!liveClean_.learning()) {
                        showGeneratorButton();
                        status(liveClean_.trained()?L"Generator profile ready. Clean track is recording.":L"No usable hum learned. Try again during a quiet moment.");
                    }
                }
                if(state_==State::Running&&listenRequested_) {
                    if(rendered) {
                        if(!monitor_.offer(liveClean_.samples(),rendered,monitorGain_,false,false,false,true))monitorUnavailable();
                    } else if(!cleaningTake_||liveClean_.failed()) {
                        if(!monitor_.offer(iter->samples.data(),length/2u,monitorGain_,saveCleaned_&&voiceFirst_,saveCleaned_&&humFilter_,saveCleaned_&&autoLevel_))monitorUnavailable();
                    }
                }
            }
        }
        if (taking && !drainingInput_ && state_!=State::Ending) {
            header->dwBytesRecorded = 0;
            if (waveInAddBuffer(device_, header, sizeof(WAVEHDR)) == MMSYSERR_NOERROR) {
                iter->queued = true;
                ++pending_;
            } else {
                disconnectInput(now);
            }
        }
        finishIfReady();
    }
    void start(bool calibration=false) {
        if (state_ != State::Idle || exportsPending() || folder_.empty()) return;
        MMRESULT result = MMSYSERR_BADDEVICEID;
        const auto selection=SendMessageW(input_,CB_GETCURSEL,0,0);
        const auto inputDevice=selection<=0 ? WAVE_MAPPER : static_cast<UINT>(SendMessageW(input_,CB_GETITEMDATA,selection,0));
        for (auto rate : {48000u, 44100u}) {
            WAVEFORMATEX spec{};
            spec.wFormatTag = WAVE_FORMAT_PCM; spec.nChannels = 1; spec.nSamplesPerSec = rate;
            spec.nAvgBytesPerSec = rate * 2u; spec.nBlockAlign = 2; spec.wBitsPerSample = 16;
            result = waveInOpen(&device_, inputDevice, &spec, reinterpret_cast<DWORD_PTR>(window_), 0, CALLBACK_WINDOW);
            if (result == MMSYSERR_NOERROR) { rate_ = rate; break; }
        }
        if (result != MMSYSERR_NOERROR) {
            device_ = nullptr;
            status(L"Could not open the selected input. Check Windows microphone permissions. " + micError(result));
            return;
        }
        wchar_t label[81]{};
        GetWindowTextW(name_, label, 81);
        if (!calibration&&!take_.start(folder_, label, rate_)) {
            waveInClose(device_); device_ = nullptr;
            status(L"Could not create a new WAV. Check the recording folder and free disk space.");
            return;
        }
        UINT activeId = inputDevice;
        if (waveInGetID(device_, &activeId) != MMSYSERR_NOERROR) activeId = inputDevice;
        currentInput_ = inputName(activeId);
        originalInterface_=inputInterface(device_);
        if(originalInterface_.empty()&&activeId!=WAVE_MAPPER)
            originalInterface_=inputInterface(reinterpret_cast<HWAVEIN>(static_cast<UINT_PTR>(activeId)));
        const bool reuse=!originalInterface_.empty()&&calibrationInput_==originalInterface_&&calibrationRate_==rate_;
        calibrationInput_=originalInterface_;calibrationRate_=rate_;
        calibrating_=calibration;calibrationReady_=false;calibrationDeadline_=GetTickCount64()+8000;
#ifdef NTK_MP3_USE_LAME
        cleaningTake_=!calibrating_&&outputFormat_!=AudioFormat::Wav;
#else
        cleaningTake_=false;
#endif
        if(cleaningTake_) liveClean_.start(take_.name(),rate_,reuse);
        else liveClean_.resetFilters(rate_,reuse);
        if(calibrating_) {
            liveClean_.learn();humFilter_=true;SetWindowTextW(humButton_,L"Hum filter: On");
        }
        showGeneratorButton();
        gate_.reset(GetTickCount64(),pauseOptions_);
        gapCount_=0;drainingInput_=false;retryInputAt_=0;
        state_ = State::Running; writeFailed_ = false; clipHold_ = 0;
        livePeak_=0; peak_=0;
        SetWindowTextW(elapsed_, L"00:00:00"); updateState();
        if (!setupBuffers()) { stop(); return; }
        status(calibrating_?L"Keep speech and music quiet. Learning the generator for two seconds.":cleaningTake_?
            (liveClean_.failed()?L"Could not start the clean track. Original WAV is recording.":
             liveClean_.learning()?L"Learning generator hum. Keep the input quiet for two seconds.":
             saveCleaned_?L"Live cleanup on. Original WAV is also recording.":L"Live cleanup off. Turn it on at any time.") :
            L"Recording original WAV directly to disk.",
            calibrating_||(cleaningTake_&&liveClean_.learning())?L"Learning hum. Keep input quiet.":cleaningTake_?
            (liveClean_.failed()?L"No clean track. Raw WAV recording.":
             saveCleaned_?L"Recording raw and cleaned audio.":L"Cleanup off. Raw WAV recording.") :
            L"Recording raw WAV.");
        if (!calibrating_ && listenRequested_ && !monitor_.open(rate_)) monitorUnavailable();
    }
    void pause() {
        if(calibrating_||(state_!=State::Running&&state_!=State::Paused)) return;
        const auto now=GetTickCount64();
        using S=ntk::InputPauseGate::State;
        if(gate_.state()==S::Manual) {
            gateEvents(gate_.manualResume(now));state_=State::Running;
            status(gate_.inputMissing()?L"Waiting for the original input.":L"Recording resumed.");
        } else if(gate_.state()!=S::Recording) {
            gate_.resumeOverride(now);state_=State::Running;
            status(gate_.inputMissing()?L"Take open. Waiting for the original input.":L"Recording resumed manually.");
        } else {
            gateEvents(gate_.manualPause(now));state_=State::Paused;
            status(L"Paused manually. Press Resume to continue.");
        }
        updateState();
    }

public:
    ~Recorder() {
        if (normalFont_) DeleteObject(normalFont_);
        if (headingFont_) DeleteObject(headingFont_);
        if (clockFont_) DeleteObject(clockFont_);
        if (panelBrush_) DeleteObject(panelBrush_);
        if (inputBrush_) DeleteObject(inputBrush_);
        if (canvasBrush_) DeleteObject(canvasBrush_);
    }

    void initialize(HWND window) {
        window_ = window; theme_=ntk::loadTheme();
        auto root = knownFolder(FOLDERID_Music);
        if (root.empty()) root = knownFolder(FOLDERID_LocalAppData);
        if (!root.empty()) folder_ = root / L"NTK Recordings";
        auto font = [](int height, int weight) {
            return CreateFontW(-height, 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
        };
        normalFont_ = font(16, FW_NORMAL); headingFont_ = font(33, FW_SEMIBOLD); clockFont_ = font(51, FW_SEMIBOLD);
        brand_ = widget(L"STATIC", L"NTK RECORDER", 0);
        title_ = widget(L"STATIC", L"Level Desk", 0, 0, headingFont_);
        subtitle_ = widget(L"STATIC", L"Live input level", 0);
        stateLabel_ = widget(L"STATIC", L"STANDBY", 0);
        elapsed_ = widget(L"STATIC", L"00:00:00", 0, 0, clockFont_);
        record_ = widget(L"BUTTON", L"Record", WS_TABSTOP | BS_OWNERDRAW, Record);
        pause_ = widget(L"BUTTON", L"Pause", WS_TABSTOP | BS_OWNERDRAW, Pause);
        stop_ = widget(L"BUTTON", L"Stop and save", WS_TABSTOP | BS_OWNERDRAW, Stop);
        settings_ = widget(L"BUTTON", L"Settings", WS_TABSTOP | BS_OWNERDRAW, Settings);
        miniButton_ = widget(L"BUTTON", L"Mini mode", WS_TABSTOP | BS_OWNERDRAW, Mini);
        folderButton_ = widget(L"BUTTON", L"Open recording folder", WS_TABSTOP | BS_OWNERDRAW, OpenFolder);
        recordPage_ = widget(L"BUTTON", L"01   Record", WS_TABSTOP | BS_OWNERDRAW, RecordPage);
        themeButton_ = widget(L"BUTTON", L"Theme: System", WS_TABSTOP | BS_OWNERDRAW, ThemeSelector);
        voiceButton_ = widget(L"BUTTON", L"Voice First: On", WS_TABSTOP | BS_OWNERDRAW, VoicePreset);
        humButton_ = widget(L"BUTTON", L"Hum filter: On", WS_TABSTOP | BS_OWNERDRAW, HumFilter);
        levelButton_ = widget(L"BUTTON", L"Auto level: On", WS_TABSTOP | BS_OWNERDRAW, AutoLevel);
        cleanedButton_ = widget(L"BUTTON", L"Live cleanup: On", WS_TABSTOP | BS_OWNERDRAW, SaveCleaned);
        learnGenerator_=widget(L"BUTTON", L"Learn generator hum", WS_TABSTOP | BS_OWNERDRAW, LearnGenerator);
        pauseDisconnectButton_=widget(L"BUTTON",L"Auto disconnect: Off",WS_TABSTOP|BS_OWNERDRAW,PauseDisconnect);
        pauseSilenceButton_=widget(L"BUTTON",L"Auto silence: Off",WS_TABSTOP|BS_OWNERDRAW,PauseSilence);
        silenceWaitButton_=widget(L"BUTTON",L"Silence wait: 3 s",WS_TABSTOP|BS_OWNERDRAW,SilenceWait);
        meterStyleButton_=widget(L"BUTTON",L"Meter: Studio Bar",WS_TABSTOP|BS_OWNERDRAW,MeterStyle);
        meterPaletteButton_=widget(L"BUTTON",L"Palette: Gold",WS_TABSTOP|BS_OWNERDRAW,MeterPalette);
#ifdef NTK_MP3_USE_LAME
        formatButton_=widget(L"BUTTON",L"Save: MP3 + WAV",WS_TABSTOP|BS_OWNERDRAW,OutputFormat);
        rateButton_=widget(L"BUTTON",L"MP3: 128 kbps",WS_TABSTOP|BS_OWNERDRAW,Mp3Rate);
#endif
        liveCopyButton_=widget(L"BUTTON",L"Save live copy",WS_TABSTOP|BS_OWNERDRAW,SaveLiveCopy);
        visualLabel_ = widget(L"STATIC", L"LIVE INPUT LEVEL", SS_LEFT);
        formatLabel_ = widget(L"STATIC", L"WAV   /   ORIGINAL", SS_RIGHT);
        label_ = widget(L"STATIC", L"Take name", 0);
        name_ = widget(L"EDIT", L"Voice take", WS_TABSTOP | ES_AUTOHSCROLL, 0, nullptr, WS_EX_CLIENTEDGE);
        SendMessageW(name_, EM_SETLIMITTEXT, 80, 0);
        inputLabel_ = widget(L"STATIC", L"Input device", 0);
        input_ = widget(L"COMBOBOX", L"", WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST);
        SendMessageW(input_,CB_ADDSTRING,0,reinterpret_cast<LPARAM>(L"Windows default input"));
        for (UINT i=0; i<waveInGetNumDevs(); ++i) {
            WAVEINCAPSW device{};
            if (waveInGetDevCapsW(i,&device,sizeof(device)) != MMSYSERR_NOERROR) continue;
            const auto option=SendMessageW(input_,CB_ADDSTRING,0,reinterpret_cast<LPARAM>(device.szPname));
            if (option>=0) SendMessageW(input_,CB_SETITEMDATA,option,static_cast<LPARAM>(i));
        }
        SendMessageW(input_,CB_SETCURSEL,0,0);
        listen_ = widget(L"BUTTON", L"Headphones: Off", WS_TABSTOP | BS_OWNERDRAW, Listen);
        warning_ = widget(L"STATIC", L"Headphone cleanup only. Your WAV is unchanged.", SS_LEFT);
        gainLabel_ = widget(L"STATIC", L"Headphone volume 35%", SS_LEFT);
        gain_ = widget(TRACKBAR_CLASSW,L"",WS_TABSTOP | TBS_HORZ | TBS_NOTICKS,MonitorLevel);
        SendMessageW(gain_,TBM_SETRANGE,TRUE,MAKELPARAM(0,100));
        SendMessageW(gain_,TBM_SETPOS,TRUE,static_cast<LPARAM>(monitorGain_));
        recordingLabel_ = widget(L"STATIC", L"Recording level 100%", SS_LEFT);
        recordingGainWidget_ = widget(TRACKBAR_CLASSW,L"",WS_TABSTOP | TBS_HORZ | TBS_NOTICKS,RecordingLevel);
        SendMessageW(recordingGainWidget_,TBM_SETRANGE,TRUE,MAKELPARAM(0,ntk::RecordingGainMax));
        SendMessageW(recordingGainWidget_,TBM_SETPOS,TRUE,static_cast<LPARAM>(recordingGain_));
        clippingLabel_ = widget(L"STATIC", L"", SS_RIGHT);
        meter_ = widget(PROGRESS_CLASSW, L"", PBS_SMOOTH);
        SendMessageW(meter_, PBM_SETRANGE, 0, MAKELPARAM(0,100));
        status_ = widget(L"STATIC", L"Ready. Click Record to start.", SS_LEFT);
        folderLabel_ = widget(L"STATIC", folder_.empty() ? L"No writable recording folder was found." : folder_.c_str(), SS_LEFT);
        refreshTheme(true);
        SetTimer(window_, 1, 120, nullptr);
        layout();
        updateState();
    }
    void layout() {
        if (!elapsed_) return;
        RECT screen{}; GetClientRect(window_,&screen);
        const int w=static_cast<int>(screen.right), p=mini_?14:20, q=w-p;
        const int width=q-p, half=(width-8)/2;
        const bool options=!mini_&&settingsOpen_;
        const bool studio=!mini_&&!options;
        auto move=[](HWND h,int x,int y,int dx,int dy){if(h) MoveWindow(h,x,y,std::max(1,dx),dy,TRUE);};
        auto show=[](HWND h,bool y){if(h) ShowWindow(h,y?SW_SHOW:SW_HIDE);};
        sidebar_={};
        tray_={p-5,mini_?6:49,q+5,mini_?241:290};
        graph_={p+8,mini_?116:171,q-8,mini_?221:269};
        footer_=mini_ ? RECT{} : RECT{p-5,347,q+5,options?706:628};
        for(auto h:{brand_,settings_}) show(h,!mini_);
        show(folderButton_,studio);show(liveCopyButton_,!options);show(meterStyleButton_,studio);show(meterPaletteButton_,studio);
        show(visualLabel_,false);show(clippingLabel_,false);
        for(auto h:{title_,subtitle_,recordPage_,folderLabel_,formatLabel_,meter_,warning_}) show(h,false);
#ifdef NTK_MP3_USE_LAME
        show(formatButton_,options);show(rateButton_,options);
#endif
        for(auto h:{label_,name_,inputLabel_,input_,themeButton_,humButton_,levelButton_,learnGenerator_,pauseDisconnectButton_,pauseSilenceButton_,silenceWaitButton_})show(h,options);
        show(cleanedButton_,true);
        for(auto h:{recordingLabel_,recordingGainWidget_,gainLabel_,gain_,listen_,voiceButton_})show(h,studio);
        move(brand_,p,16,width-110,24); move(settings_,q-100,8,100,34);
        const int statusTop=mini_?17:64;
        move(stateLabel_,p+8,statusTop,width-16,23);
        move(elapsed_,p+8,statusTop+27,width-16,61);
        move(visualLabel_,p+8,mini_?110:140,width-113,20);
        move(clippingLabel_,q-99,mini_?110:140,91,20);
        const int transport=mini_?245:300, third=(width-16)/3;
        move(record_,p,transport,third,42);
        move(pause_,p+third+8,transport,third,42);
        move(stop_,p+2*(third+8),transport,width-2*(third+8),42);
        move(status_,p+5,mini_?293:362,width-10,mini_?57:43);
        move(miniButton_,q-106,mini_?354:635,106,37);
        move(folderButton_,p,635,width-114,37);
        move(liveCopyButton_,p,mini_?354:592,mini_?width-114:half,36);
        if(mini_)move(cleanedButton_,p+8,224,width-16,22);
        else if(studio)move(cleanedButton_,p+half+12,592,half-8,36);
        if(studio) {
            move(recordingLabel_,p+8,421,half-8,22);move(gainLabel_,p+half+12,421,half-8,22);
            move(recordingGainWidget_,p+8,446,half-8,29);move(gain_,p+half+12,446,half-8,29);
            move(listen_,p+8,492,half-8,34);move(voiceButton_,p+half+12,492,half-8,34);
            move(meterStyleButton_,p+8,550,half-8,35);move(meterPaletteButton_,p+half+12,550,half-8,35);
        }
        if(options) {
            move(inputLabel_,p+8,414,95,22);move(input_,p+107,408,width-115,165);
            move(label_,p+8,454,95,23);move(name_,p+107,450,width-115,31);
            move(themeButton_,p+8,494,half-8,34);move(cleanedButton_,p+half+12,494,half-8,34);
            move(humButton_,p+8,536,half-8,34);move(levelButton_,p+half+12,536,half-8,34);
            move(pauseDisconnectButton_,p+8,578,half-8,34);move(pauseSilenceButton_,p+half+12,578,half-8,34);
            move(silenceWaitButton_,p+8,617,half-8,31);
            move(learnGenerator_,p+half+12,617,half-8,31);
#ifdef NTK_MP3_USE_LAME
            move(formatButton_,p+8,658,half-8,33);move(rateButton_,p+half+12,658,half-8,33);
#endif
        }
        InvalidateRect(window_,nullptr,TRUE);
    }
    void command(int id) {
        switch (id) {
        case Record: start(); break;
        case Stop: stop(); break;
        case Pause: pause(); break;
        case Listen: toggleListening(); break;
        case VoicePreset:
            voiceFirst_ = !voiceFirst_;
            SetWindowTextW(voiceButton_,voiceFirst_ ? L"Voice First: On" : L"Voice First: Off");
            InvalidateRect(voiceButton_,nullptr,TRUE);
            break;
        case HumFilter:
            humFilter_=!humFilter_; SetWindowTextW(humButton_,humFilter_?L"Hum filter: On":L"Hum filter: Off");
            InvalidateRect(humButton_,nullptr,TRUE); break;
        case AutoLevel:
            autoLevel_=!autoLevel_; SetWindowTextW(levelButton_,autoLevel_?L"Auto level: On":L"Auto level: Off");
            InvalidateRect(levelButton_,nullptr,TRUE); break;
        case SaveCleaned:
            if(calibrating_||state_==State::Ending||exportsPending()||
               (state_!=State::Idle&&!liveClean_.open()))break;
            saveCleaned_=!saveCleaned_;
            if(cleaningTake_&&(state_==State::Running||state_==State::Paused))
                logGap(saveCleaned_?"cleanup_on":"cleanup_off");
            SetWindowTextW(cleanedButton_,saveCleaned_?L"Live cleanup: On":L"Live cleanup: Off");
            status(saveCleaned_?(liveClean_.trained()?L"Cleanup on from here. The original WAV stays raw.":
                L"Cleanup on. Use Learn generator hum for stronger suppression.") :
                L"Live cleanup off. Audio passes through from here; earlier audio is unchanged.",
                saveCleaned_?(liveClean_.trained()?L"Cleanup on. Raw WAV unchanged.":
                    L"Cleanup on. Learn hum in Settings."):L"Cleanup off. Earlier audio unchanged.");
            InvalidateRect(cleanedButton_,nullptr,TRUE); break;
        case LearnGenerator:
            if(state_==State::Idle&&!exportsPending()){
                if(!saveCleaned_){saveCleaned_=true;SetWindowTextW(cleanedButton_,L"Live cleanup: On");}
#ifdef NTK_MP3_USE_LAME
                if(outputFormat_==AudioFormat::Wav){
                    status(L"Choose MP3 for live cleanup. WAV only keeps raw audio.");
                    break;
                }
#endif
                start(true);
            } else if(state_==State::Running&&liveClean_.open()&&!liveClean_.learning()){
                liveClean_.learn();humFilter_=true;SetWindowTextW(humButton_,L"Hum filter: On");
                status(L"Learning generator hum. Keep speech and music quiet for two seconds.");
            }
            showGeneratorButton();break;
#ifdef NTK_MP3_USE_LAME
        case OutputFormat: case Mp3Rate: {
            const bool choosingFormat=id==OutputFormat;
            if(state_!=State::Idle||exportsPending()||(!choosingFormat&&outputFormat_==AudioFormat::Wav))break;
            if(const auto menu=CreatePopupMenu()) {
#ifdef NTK_ENABLE_EXTRA_FORMATS
                constexpr unsigned numFormats=4;
#else
                constexpr unsigned numFormats=2;
#endif
                const HWND anchor=choosingFormat?formatButton_:rateButton_;
                const auto add=[&](unsigned i,bool checked,const wchar_t* label){AppendMenuW(menu,MF_STRING|(checked?MF_CHECKED:0),i+1,label);};
                const auto rates=[&](const auto& values,unsigned current){
                    for(unsigned i=0;i<values.size();++i)add(i,values[i]==current,(std::to_wstring(values[i])+L" kbps").c_str());
                };
                if(choosingFormat) {
                    for(unsigned i=0;i<numFormats;++i)add(i,static_cast<unsigned>(outputFormat_)==i,formatLabels_[i]);
                } else if(outputFormat_==AudioFormat::Mp3) rates(ntk::kMp3Bitrates,mp3Bitrate_);
#ifdef NTK_ENABLE_EXTRA_FORMATS
                else if(outputFormat_==AudioFormat::Aac) rates(ntk::kAacBitrates,aacBitrate_);
                else for(unsigned i=0;i<3;++i)add(i,static_cast<unsigned>(oggQuality_)==i,qualityLabels_[i]);
#endif
                RECT r{};GetWindowRect(anchor,&r);
                const auto selected=static_cast<unsigned>(TrackPopupMenu(menu,TPM_RETURNCMD|TPM_NONOTIFY,r.left,r.bottom,0,window_,nullptr));
                DestroyMenu(menu);
                if(!selected)break;
                if(choosingFormat&&selected<=numFormats) outputFormat_=static_cast<AudioFormat>(selected-1);
                else if(!choosingFormat&&outputFormat_==AudioFormat::Mp3&&selected<=ntk::kMp3Bitrates.size())mp3Bitrate_=ntk::kMp3Bitrates[selected-1];
#ifdef NTK_ENABLE_EXTRA_FORMATS
                else if(!choosingFormat&&outputFormat_==AudioFormat::Aac&&selected<=ntk::kAacBitrates.size())aacBitrate_=ntk::kAacBitrates[selected-1];
                else if(!choosingFormat&&outputFormat_==AudioFormat::Ogg&&selected<=3)oggQuality_=static_cast<ntk::OggQuality>(selected-1);
#endif
                showFormatChoices();
                updateState();
            }
            break;
        }
#endif
        case SaveLiveCopy: saveSnapshot();break;
        case MeterStyle: case MeterPalette: {
            const bool meter=id==MeterStyle;
            const auto button=meter?meterStyleButton_:meterPaletteButton_;
            const auto names=meter?ntk::level_desk::ModeNames:ntk::level_desk::PaletteNames;
            const auto current=meter?static_cast<unsigned>(meterMode_):static_cast<unsigned>(meterPalette_);
            if(const auto menu=CreatePopupMenu()) {
                for(unsigned i=0;i<6;++i) AppendMenuW(menu,MF_STRING|(i==current?MF_CHECKED:0),i+1,names[i]);
                RECT r{};GetWindowRect(button,&r);
                const auto selected=TrackPopupMenu(menu,TPM_RETURNCMD|TPM_NONOTIFY,r.left,r.bottom,0,window_,nullptr);
                DestroyMenu(menu);
                if(selected>=1&&selected<=6) {
                    if(meter)meterMode_=static_cast<ntk::level_desk::Mode>(selected-1);
                    else meterPalette_=static_cast<ntk::level_desk::Palette>(selected-1);
                    SetWindowTextW(button,(std::wstring(meter?L"Meter: ":L"Palette: ")+names[selected-1]).c_str());
                    InvalidateRect(window_,&graph_,FALSE);
                }
            }
            break;
        }
        case PauseDisconnect:
            if(state_!=State::Idle)break;
            pauseOptions_.pauseOnDisconnect=!pauseOptions_.pauseOnDisconnect;
            SetWindowTextW(pauseDisconnectButton_,pauseOptions_.pauseOnDisconnect?L"Auto disconnect: On":L"Auto disconnect: Off");break;
        case PauseSilence:
            if(state_!=State::Idle)break;
            pauseOptions_.pauseOnSilence=!pauseOptions_.pauseOnSilence;
            SetWindowTextW(pauseSilenceButton_,pauseOptions_.pauseOnSilence?L"Auto silence: On":L"Auto silence: Off");break;
        case SilenceWait:
            if(state_!=State::Idle)break;
            pauseOptions_.silenceMs=pauseOptions_.silenceMs==3000?5000:pauseOptions_.silenceMs==5000?10000:3000;
            SetWindowTextW(silenceWaitButton_,(L"Silence wait: "+std::to_wstring(pauseOptions_.silenceMs/1000)+L" s").c_str());break;
        case ThemeSelector:
            theme_=static_cast<ntk::Theme>((static_cast<DWORD>(theme_)+1)%3);
            ntk::saveTheme(theme_); refreshTheme(true); break;
        case RecordPage: settingsOpen_=false; layout(); break;
        case Settings:
            settingsOpen_ = !settingsOpen_;
            layout();
            if (settingsOpen_) SetFocus(name_);
            break;
        case OpenFolder: {
            std::error_code error;
            if (!folder_.empty()) fs::create_directories(folder_, error);
            if (!folder_.empty() && !error) ShellExecuteW(window_,L"open",folder_.c_str(),nullptr,nullptr,SW_SHOWNORMAL);
            else status(L"Could not open the recording folder.");
            break;
        }
        case Mini: {
            mini_ = !mini_;
            if (mini_) {
                GetWindowRect(window_, &restore_);
                SetWindowPos(window_, HWND_TOPMOST, restore_.left, restore_.top, 338, 438, SWP_SHOWWINDOW);
                SetWindowTextW(miniButton_, L"Expand"); SetWindowTextW(window_, L"NTK Recorder \x00b7 Mini");
            } else {
                SetWindowPos(window_,HWND_NOTOPMOST,restore_.left,restore_.top,restore_.right-restore_.left,
                    restore_.bottom-restore_.top,SWP_SHOWWINDOW);
                SetWindowTextW(miniButton_,L"Mini mode"); SetWindowTextW(window_, L"NTK Recorder");
            }
            SetWindowTextW(stop_,mini_?L"Stop":L"Stop and save");
            const auto style=GetWindowLongPtrW(stateLabel_,GWL_STYLE);
            SetWindowLongPtrW(stateLabel_,GWL_STYLE,mini_?style|SS_ENDELLIPSIS:style&~SS_ENDELLIPSIS);
            showStatus();
            updateState();
            layout(); break;
        }
        default: break;
        }
    }
    LRESULT message(UINT msg, WPARAM w, LPARAM l) {
        switch (msg) {
        case WM_SIZE: layout(); return 0;
        case WM_SETTINGCHANGE:
        case WM_SYSCOLORCHANGE: refreshTheme(true); return 0;
        case WM_ERASEBKGND: return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps{}; const auto dc=BeginPaint(window_,&ps); paintStudio(dc); EndPaint(window_,&ps); return 0;
        }
        case WM_DRAWITEM: return drawButton(*reinterpret_cast<DRAWITEMSTRUCT*>(l)) ? TRUE : FALSE;
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLOREDIT:
        case WM_CTLCOLORLISTBOX: {
            const auto dc=reinterpret_cast<HDC>(w);
            const auto ctrl=reinterpret_cast<HWND>(l);
            const auto color=ctrl==clippingLabel_ ? colors_.coral : ctrl==stateLabel_ ? colors_.mint :
                ctrl==formatLabel_ || ctrl==warning_ || ctrl==visualLabel_ ? colors_.muted : colors_.ink;
            SetTextColor(dc,color);
            const bool field=msg!=WM_CTLCOLORSTATIC || ctrl==name_ || ctrl==input_;
            const bool onCanvas=mini_&&ctrl==status_;
            const auto background=field?colors_.inset:onCanvas?colors_.canvas:colors_.panel;
            SetBkMode(dc,OPAQUE);
            SetBkColor(dc,background);
            // Nontransparent controls erase their full bounds before painting.
            // A null brush leaves old digits/status strings visible as they change.
            const auto brush=field?inputBrush_:onCanvas?canvasBrush_:panelBrush_;
            return reinterpret_cast<LRESULT>(brush?brush:GetSysColorBrush(COLOR_WINDOW));
        }
        case WM_GETMINMAXINFO: {
            auto* minmax = reinterpret_cast<MINMAXINFO*>(l);
            minmax->ptMinTrackSize = mini_ ? POINT{320,438} : POINT{435,760};
            return 0;
        }
        case WM_COMMAND: if (HIWORD(w) == BN_CLICKED) command(LOWORD(w)); return 0;
        case MM_WIM_DATA: capture(w, reinterpret_cast<WAVEHDR*>(l)); return 0;
        case WM_HSCROLL:
            if (reinterpret_cast<HWND>(l) == gain_) readMonitorVolume();
            else if (reinterpret_cast<HWND>(l) == recordingGainWidget_) readRecordingLevel();
            return 0;
        case WM_TIMER: {
            if(calibrating_&&state_==State::Running&&GetTickCount64()>=calibrationDeadline_)stop();
            if(!calibrating_&&(state_==State::Running||state_==State::Paused)) {
                const auto now=GetTickCount64();
                const auto events=gate_.tick(now);
                gateEvents(events);
                if((events&ntk::InputPauseGate::InputLost)&&device_&&!originalInterface_.empty())disconnectInput(now);
                retryInput(now);
            }
            if(snapshot_.valid()&&snapshot_.wait_for(std::chrono::seconds(0))==std::future_status::ready)
                status(snapshot_.get()?L"Live copy saved.":L"Live copy failed or already exists. Your original is unchanged.");
            EnableWindow(liveCopyButton_,!calibrating_&&!snapshot_.valid()&&!choosingSnapshot_&&snapshotSource().size()&&
                (state_==State::Running||state_==State::Paused));
            livePeak_=static_cast<float>(peak_)/32768.f;
            InvalidateRect(window_,&graph_,FALSE);
            peak_ = 0;
            if (++themeTick_ >= 12) { themeTick_=0; if (theme_ == ntk::Theme::System) refreshTheme(); }
            SetWindowTextW(clippingLabel_,clipHold_ ? L"CLIPPING" : L"");
            if (clipHold_) --clipHold_;
            if (state_ == State::Ending) finishIfReady();
#ifdef NTK_MP3_USE_LAME
            if(audioFuture_.valid()&&audioFuture_.wait_for(std::chrono::seconds(0))==std::future_status::ready) {
                const auto result=audioFuture_.get();
                status(result.ok?L"Audio export saved alongside the raw WAV.":result.error,
                    result.ok?L"Export and raw WAV saved.":L"Export failed. Raw WAV kept.");
                updateState();
                if(closeAfterStop_&&!exportsPending()){DestroyWindow(window_);return 0;}
            }
#endif
            return 0;
        }
        case WM_CLOSE:
            if (exportsPending()) {
                closeAfterStop_=true; status(L"Original WAV saved. Recorder will close when exports finish.");
            } else if (state_ == State::Idle) DestroyWindow(window_);
            else { closeAfterStop_ = true; stop(); }
            return 0;
        case WM_DESTROY: KillTimer(window_,1); PostQuitMessage(0); return 0;
        default: return DefWindowProcW(window_,msg,w,l);
        }
    }
};

LRESULT CALLBACK wndProc(HWND h, UINT message, WPARAM w, LPARAM l) {
    auto* app = reinterpret_cast<Recorder*>(GetWindowLongPtrW(h,GWLP_USERDATA));
    if (message == WM_CREATE) {
        app = static_cast<Recorder*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);
        SetWindowLongPtrW(h,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(app));
        app->initialize(h); return 0;
    }
    return app ? app->message(message,w,l) : DefWindowProcW(h,message,w,l);
}

int selfTest(const fs::path& directory) {
    DiskTake f;
    if (!f.start(directory,L"Road: Test / Session?",48000)) return 3;
    std::array<int16_t,4800> samples{};
    samples.fill(1234);
    if (!f.append(samples.data(),static_cast<uint32_t>(samples.size()*sizeof(samples[0])))) return 4;
    if (!f.finish()) return 5;
    return 0;
}
int snapshotSelfTest(const fs::path& directory) {
    DiskTake f;
    if(!f.start(directory,L"Live take",48000))return 30;
    std::array<std::int16_t,480> block{};block.fill(1234);
    if(!f.append(block.data(),960))return 31;
    const auto copied=f.size();
    block.fill(5678);
    if(!f.append(block.data(),960))return 32;
    const auto target=directory/L"Snapshot.wav";
    if(!ntk::liveCopy(f.name(),target,48000,copied))return 33;
    if(ntk::liveCopy(f.name(),target,48000,copied))return 34;
    if(!f.append(block.data(),960)||!f.finish())return 35;
    return 0;
}
int cleanupSelfTest(const fs::path& directory) {
    if (selfTest(directory) != 0) return 10;
    for (const auto& entry : fs::directory_iterator(directory)) {
        if (entry.path().extension()!=L".wav") continue;
        const auto output=directory/L"Processed test.wav";
        if (!ntk::createCleanedWav(entry.path(),output,48000,9600,{})) return 11;
        if (ntk::createCleanedWav(entry.path(),output,48000,9600,{})) return 12;
        return 0;
    }
    return 13;
}
int liveCleanSelfTest(const fs::path& directory) {
    constexpr unsigned rate=48000;
    constexpr ntk::CleanupOptions options{false,true,false};
    DiskTake raw;
    if(!raw.start(directory,L"Live cleanup check",rate))return 51;
    LiveCleanTake live;
    live.resetFilters(rate,false);
    live.learn();
    std::array<int16_t,960> block{};
    constexpr double pi=3.14159265358979323846;
    const auto fill=[&](unsigned start,bool speech){
        for(unsigned i=0;i<block.size();++i){
            const double t=static_cast<double>(start+i)/rate;
            block[i]=static_cast<int16_t>(1100*std::sin(2*pi*1600*t)+780*std::sin(2*pi*1740*t)
                +(speech?2700*std::sin(2*pi*420*t):0));
        }
    };
    for(unsigned at=0;at<2*rate;at+=static_cast<unsigned>(block.size())){
        fill(at,false);live.calibrate(block.data(),static_cast<unsigned>(block.size()));
    }
    if(!live.trained()||!live.start(raw.name(),rate,true))return 52;
    for(unsigned at=0;at<2*rate;at+=static_cast<unsigned>(block.size())){
        fill(at,true);
        if(!raw.append(block.data(),sizeof block))return 53;
        live.put(block.data(),static_cast<unsigned>(block.size()),at<rate?ntk::CleanupOptions{false,false,false}:options);
        if(live.failed())return 54;
        if(at==rate){
            const auto& partial=live.disk();
            if(!partial.size()||!ntk::liveCopy(partial.name(),directory/L"Clean live snapshot.wav",rate,partial.size()))return 55;
        }
    }
    if(!raw.finish()||!live.finish(options)||live.disk().size()!=raw.size())return 56;
#ifdef NTK_MP3_USE_LAME
    auto mp3=raw.name();mp3.replace_extension(L".mp3");
    if(!ntk::exportMp3(live.disk().name().wstring(),mp3.wstring()).ok)return 57;
#endif
    return 0;
}
int WINAPI wWinMain(HINSTANCE instance,HINSTANCE,LPWSTR,int show) {
    int argc=0;
    if (auto argv = CommandLineToArgvW(GetCommandLineW(), &argc)) {
        if(argc==3&&std::wstring_view(argv[1])==L"--self-test-live-clean"){
            const fs::path folder(argv[2]);LocalFree(argv);
            try {return liveCleanSelfTest(folder);}catch(...){return 58;}
        }
        if (argc == 3 && std::wstring_view(argv[1]) == L"--self-test-snapshot") {
            const fs::path folder(argv[2]);LocalFree(argv);
            try {return snapshotSelfTest(folder);}catch(...){return 36;}
        }
#ifdef NTK_MP3_USE_LAME
#ifdef NTK_ENABLE_EXTRA_FORMATS
        if (argc == 3 && std::wstring_view(argv[1]) == L"--self-test-formats") {
            const fs::path folder(argv[2]);LocalFree(argv);
            try {
                if(selfTest(folder)!=0)return 46;
                for(const auto& entry:fs::directory_iterator(folder)) if(entry.path().extension()==L".wav") {
                    const auto in=entry.path().wstring();
                    if(!ntk::exportAac(in,(folder/L"Recorder-128.m4a").wstring()).ok)return 47;
                    if(!ntk::exportOgg(in,(folder/L"Recorder-Standard.ogg").wstring()).ok)return 48;
                    return 0;
                }
                return 49;
            }catch(...){return 50;}
        }
#endif
        if (argc == 3 && std::wstring_view(argv[1]) == L"--self-test-mp3") {
            const fs::path folder(argv[2]);LocalFree(argv);
            try {
                if(selfTest(folder)!=0)return 38;
                for(const auto& e:fs::directory_iterator(folder)) if(e.path().extension()==L".wav") {
                    return ntk::exportMp3(e.path().wstring(),(folder/L"Recorder-128.mp3").wstring()).ok?0:39;
                }
                return 40;
            }catch(...){return 41;}
        }
#endif
        if (argc == 3 && std::wstring_view(argv[1]) == L"--self-test-cleanup") {
            const fs::path folder(argv[2]);
            LocalFree(argv);
            try { return cleanupSelfTest(folder); } catch (...) { return 14; }
        }
        if (argc == 3 && std::wstring_view(argv[1]) == L"--self-test") {
            const fs::path folder(argv[2]);
            LocalFree(argv);
            try { return selfTest(folder); } catch (...) { return 6; }
        }
        LocalFree(argv);
    }
    INITCOMMONCONTROLSEX controls{sizeof(controls),ICC_PROGRESS_CLASS | ICC_BAR_CLASSES};
    InitCommonControlsEx(&controls);
    Recorder app;
    WNDCLASSW cls{};
    cls.hInstance=instance; cls.lpszClassName=ClassName; cls.lpfnWndProc=wndProc;
    cls.hCursor=LoadCursorW(nullptr,IDC_ARROW);
    cls.hIcon=LoadIconW(instance,MAKEINTRESOURCEW(101));
    cls.hbrBackground=reinterpret_cast<HBRUSH>(COLOR_WINDOW+1);
    if (!RegisterClassW(&cls)) return 1;
    auto window=CreateWindowExW(0,ClassName,L"NTK Recorder",WS_OVERLAPPEDWINDOW|WS_CLIPCHILDREN,
        CW_USEDEFAULT,CW_USEDEFAULT,478,784,nullptr,nullptr,instance,&app);
    if (!window) return 2;
    ShowWindow(window,show); UpdateWindow(window);
    MSG message{};
    while (GetMessageW(&message,nullptr,0,0)>0) {
        if (!IsDialogMessageW(window,&message)) { TranslateMessage(&message);DispatchMessageW(&message); }
    }
    return static_cast<int>(message.wParam);
}
