#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <commctrl.h>
#include <mmsystem.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cwchar>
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

#pragma comment(lib,"winmm.lib")
#pragma comment(lib,"comctl32.lib")
#pragma comment(lib,"shell32.lib")
#pragma comment(lib,"ole32.lib")
#pragma comment(lib,"uuid.lib")
#pragma comment(lib,"user32.lib")
#pragma comment(lib,"gdi32.lib")
#pragma comment(lib,"advapi32.lib")

namespace fs = std::filesystem;
using byte = uint8_t;
constexpr wchar_t ClassName[] = L"NTKRecorderNativeWin32";
enum IDs { Record = 101, Pause, Stop, Settings, Mini, OpenFolder, Listen, MonitorLevel, RecordingLevel, VoicePreset, ThemeSelector, RecordPage, HumFilter, AutoLevel, SaveCleaned };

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
    bool offer(const int16_t* source, unsigned count, unsigned gain, bool voiceFirst, bool humFilter, bool autoLevel) {
        if (!output_) return false;
        if (!count || !gain) return true;
        for (auto& block : pool_) {
            if (!block.prepared || (block.header.dwFlags & WHDR_INQUEUE)) continue;
            const unsigned n = std::min(count,ntk::ChunkSamples);
            std::copy_n(source,n,block.pcm.begin());
            cleanup_.process(block.pcm.data(),n,humFilter,autoLevel);
            voice_.process(block.pcm.data(),n,voiceFirst);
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
    ntk::Theme theme_ = ntk::Theme::System;
    ntk::Palette colors_{};
    HBRUSH panelBrush_ = nullptr, inputBrush_ = nullptr;
    bool dark_ = false, contrast_ = false, paletteReady_ = false, voiceFirst_ = true, humFilter_ = true, autoLevel_ = true;
    RECT tray_{}, graph_{}, footer_{}, sidebar_{};
    std::array<int, 44> history_{};
    unsigned themeTick_ = 0;
    std::future<bool> cleanFuture_;
    bool saveCleaned_ = false;
    fs::path cleanTarget_;
    HFONT headingFont_ = nullptr, normalFont_ = nullptr, clockFont_ = nullptr;
    State state_ = State::Idle;
    HWAVEIN device_ = nullptr;
    unsigned rate_ = 48000;
    bool closeAfterStop_ = false, settingsOpen_ = false, mini_ = false, writeFailed_ = false;
    unsigned pending_ = 0, monitorGain_ = 35, recordingGain_ = 100, clipHold_ = 0;
    bool listenRequested_ = false;
    MonitorOutput monitor_;
    int peak_ = 0;
    RECT restore_{};
    DiskTake take_;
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
        panelBrush_ = CreateSolidBrush(colors_.panel); inputBrush_ = CreateSolidBrush(colors_.inset);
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
        if (graph_.right > graph_.left) {
            ntk::roundBox(dc,graph_,14,colors_.inset,colors_.line);
            const int x=graph_.left+13,y=graph_.bottom-12;
            const int stride=std::max(2,static_cast<int>((graph_.right-x-12)/history_.size()));
            for (size_t i=0;i<history_.size();++i) {
                const int v=history_[i];
                const int h=std::max(2,static_cast<int>((graph_.bottom-graph_.top-26) * v / 100));
                const int j=x+static_cast<int>(i)*stride;
                RECT bar{j,y-h,j+std::max(1,stride-3),y};
                ntk::rectangle(dc,bar,v>96 ? colors_.coral : v>0 ? colors_.mint : colors_.line);
            }
        }
    }
    bool drawButton(const DRAWITEMSTRUCT& d) const {
        if (d.CtlType != ODT_BUTTON) return false;
        const auto id=d.CtlID;
        const bool disabled=(d.itemState&ODS_DISABLED)!=0;
        const bool isRecord=id==Record && !disabled;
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
    void status(const std::wstring& message) { SetWindowTextW(status_, message.c_str()); }
    void updateState() {
        const bool idle = state_ == State::Idle && !cleanFuture_.valid();
        EnableWindow(record_, idle && !folder_.empty());
        EnableWindow(name_, idle);
        EnableWindow(input_, idle);
        EnableWindow(pause_, state_ == State::Running || state_ == State::Paused);
        EnableWindow(stop_, state_ == State::Running || state_ == State::Paused);
        SetWindowTextW(pause_, state_ == State::Paused ? L"Resume" : L"Pause");
        SetWindowTextW(stateLabel_, state_ == State::Running ? L"RECORDING"
            : state_ == State::Paused ? L"PAUSED" : state_ == State::Ending || cleanFuture_.valid() ? L"SAVING" : L"STANDBY");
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
        status(L"Monitoring is unavailable on the default Windows output. Disk recording continues.");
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
        const bool safe = take_.finish();
        if (!take_.name().empty()) status(
            !safe || writeFailed_ ? L"Recording interrupted. Check the file in the recording folder." :
            take_.size() ? L"Saved " + take_.name().filename().wstring() :
            L"No microphone audio was received. The file will be empty."
        );
        state_ = State::Idle;
        if (safe && !writeFailed_ && take_.size() && saveCleaned_) {
            const auto raw=take_.name();
            cleanTarget_=raw.parent_path()/(raw.stem().wstring()+L"-Clean.wav");
            try {
                cleanFuture_=std::async(std::launch::async,[raw,target=cleanTarget_,rate=rate_,size=take_.size(),
                    options=ntk::CleanupOptions{voiceFirst_,humFilter_,autoLevel_}] {
                    try { return ntk::createCleanedWav(raw,target,rate,size,options); } catch (...) { return false; }
                });
                status(L"Original WAV saved. Preparing a separate cleaned copy.");
            } catch (...) { status(L"Original WAV saved. Could not start the cleaned copy."); }
        }
        updateState();
        if (closeAfterStop_ && !cleanFuture_.valid()) DestroyWindow(window_);
    }
    void stop() {
        if (!device_ || state_ == State::Ending || state_ == State::Idle) return;
        state_ = State::Ending;
        monitor_.close();
        updateState();
        if (waveInReset(device_) != MMSYSERR_NOERROR) {
            status(L"Windows could not stop the microphone yet. Waiting for its audio packets.");
        }
        finishIfReady();
    }
    void capture(WPARAM input, WAVEHDR* header) {
        if (!device_ || reinterpret_cast<HWAVEIN>(input) != device_ || !header) return;
        auto iter = std::find_if(chunks_.begin(), chunks_.end(), [header](auto const& c) { return &c.header == header; });
        if (iter == chunks_.end() || !iter->queued || !(header->dwFlags & WHDR_DONE)) return;
        iter->queued = false;
        --pending_;
        const auto length = std::min<DWORD>(header->dwBytesRecorded, header->dwBufferLength) & ~1u;
        if (length && !writeFailed_) {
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
                if (state_ == State::Running && listenRequested_
                    && !monitor_.offer(iter->samples.data(),length/2u,monitorGain_,voiceFirst_,humFilter_,autoLevel_)) monitorUnavailable();
            }
        }
        if (state_ == State::Running || state_ == State::Paused) {
            header->dwBytesRecorded = 0;
            if (waveInAddBuffer(device_, header, sizeof(WAVEHDR)) == MMSYSERR_NOERROR) {
                iter->queued = true;
                ++pending_;
            } else {
                status(L"The microphone disconnected or Windows could not queue more audio.");
                stop();
            }
        }
        finishIfReady();
    }
    void start() {
        if (state_ != State::Idle || cleanFuture_.valid() || folder_.empty()) return;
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
        if (!take_.start(folder_, label, rate_)) {
            waveInClose(device_); device_ = nullptr;
            status(L"Could not create a new WAV. Check the recording folder and free disk space.");
            return;
        }
        state_ = State::Running; writeFailed_ = false; clipHold_ = 0;
        history_.fill(0); peak_=0;
        SetWindowTextW(elapsed_, L"00:00:00"); updateState();
        for (auto& c : chunks_) {
            c.header = WAVEHDR{};
            c.header.lpData = reinterpret_cast<LPSTR>(c.samples.data());
            c.header.dwBufferLength = sizeof(c.samples);
            if (waveInPrepareHeader(device_, &c.header, sizeof(c.header)) != MMSYSERR_NOERROR) { stop(); return; }
            c.prepared = true;
            if (waveInAddBuffer(device_, &c.header, sizeof(c.header)) != MMSYSERR_NOERROR) { stop(); return; }
            c.queued = true; ++pending_;
        }
        if (waveInStart(device_) != MMSYSERR_NOERROR) { stop(); return; }
        status(L"Recording mono PCM directly to " + take_.name().filename().wstring());
        if (listenRequested_ && !monitor_.open(rate_)) monitorUnavailable();
    }
    void pause() {
        if (state_ == State::Running) {
            if (waveInStop(device_) == MMSYSERR_NOERROR) {
                state_ = State::Paused; monitor_.close(); status(L"Paused. Written audio remains in the WAV.");
            }
        } else if (state_ == State::Paused && waveInStart(device_) == MMSYSERR_NOERROR) {
            state_ = State::Running; status(L"Recording resumed.");
            if (listenRequested_ && !monitor_.open(rate_)) monitorUnavailable();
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
        brand_ = widget(L"STATIC", L"NTK RECORDER   /   CHURCH AUDIO WORKSPACE", 0);
        title_ = widget(L"STATIC", L"Ready for the service.", 0, 0, headingFont_);
        subtitle_ = widget(L"STATIC", L"Record your church feed. Use headphones to check what comes in.", 0);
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
        cleanedButton_ = widget(L"BUTTON", L"Save cleaned copy: Off", WS_TABSTOP | BS_OWNERDRAW, SaveCleaned);
        visualLabel_ = widget(L"STATIC", L"INPUT LEVEL HISTORY", SS_LEFT);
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
        RECT client{}; GetClientRect(window_, &client);
        const int w=std::max(480,static_cast<int>(client.right));
        auto move=[](HWND h,int x,int y,int dx,int dy){if(h) MoveWindow(h,x,y,std::max(1,dx),dy,TRUE);};
        auto show=[](HWND h,bool visible){if(h) ShowWindow(h,visible?SW_SHOW:SW_HIDE);};
        const bool wide=!mini_ && w>=790;
        const bool showSettings=!mini_&&settingsOpen_;
        const int left=wide?188:24, pad=mini_?14:left+16, right=w-(mini_?14:24);
        const int full=right-pad;
        sidebar_=wide?RECT{0,64,164,client.bottom}:RECT{};
        tray_=mini_?RECT{7,7,w-7,275}:RECT{left,153,w-19,516};
        graph_=mini_?RECT{}:RECT{pad,268,right,383};
        footer_=mini_?RECT{}:RECT{left,529,w-19,showSettings?706:640};
        for (auto h:{brand_,title_,subtitle_,folderLabel_,folderButton_,settings_,visualLabel_,formatLabel_}) show(h,!mini_);
        show(recordPage_,wide);
        for(auto h:{label_,name_,inputLabel_,input_,themeButton_,humButton_,levelButton_,cleanedButton_}) show(h,showSettings);
        show(meter_,mini_); show(warning_,!mini_);
        move(brand_,24,20,w-190,27); move(miniButton_,mini_?right-101:w-135,mini_?82:14,101,38);
        move(settings_,wide?12:w-248,wide?130:14,101,38);move(recordPage_,12,80,140,38);
        move(title_,left,77,w-left-24,50); move(subtitle_,left,124,w-left-24,25);
        int top=mini_?17:169;
        move(stateLabel_,pad,top,full-134,23); move(elapsed_,pad,top+26,full-105,62);
        move(formatLabel_,right-180,top,180,22);
        int buttons=mini_?82:top+48;
        int btnX=mini_?pad:right-309;
        move(record_,btnX,buttons,91,38);move(pause_,btnX+99,buttons,80,38);move(stop_,btnX+187,buttons,117,38);
        if(!mini_) move(visualLabel_,pad,246,full,22);
        else move(meter_,pad,126,full,12);
        const int gains=mini_?149:394;
        move(recordingLabel_,pad,gains,162,22); move(recordingGainWidget_,pad+164,gains-2,full-248,26);
        move(clippingLabel_,right-81,gains,81,22);
        move(gainLabel_,pad,gains+33,162,22);move(gain_,pad+164,gains+30,full-164,28);
        move(listen_,pad,gains+64,142,34);move(voiceButton_,pad+153,gains+64,145,34);
        move(warning_,pad+310,gains+64,full-310,39);
        move(status_,pad,mini_?251:544,full,42);
        if(!mini_) {
            move(folderLabel_,pad,600,full-181,31); move(folderButton_,right-179,590,179,38);
            if(showSettings) {
                move(label_,pad,642,83,22);move(name_,pad+88,636,std::max(75,full-419),30);
                move(inputLabel_,pad,674,83,23);move(input_,pad+88,669,std::max(84,full-396),168);
                move(themeButton_,right-144,635,144,30);
                move(cleanedButton_,right-322,635,170,30);
                move(humButton_,right-293,670,142,30);
                move(levelButton_,right-144,670,144,30);
            }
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
            saveCleaned_=!saveCleaned_;
            SetWindowTextW(cleanedButton_,saveCleaned_?L"Save cleaned copy: On":L"Save cleaned copy: Off");
            InvalidateRect(cleanedButton_,nullptr,TRUE); break;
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
        case Mini:
            mini_ = !mini_;
            if (mini_) {
                GetWindowRect(window_, &restore_);
                SetWindowPos(window_, HWND_TOPMOST, restore_.left, restore_.top, 540, 335, SWP_SHOWWINDOW);
                SetWindowTextW(miniButton_, L"Expand"); SetWindowTextW(window_, L"NTK Recorder \x00b7 Mini");
            } else {
                SetWindowPos(window_,HWND_NOTOPMOST,restore_.left,restore_.top,restore_.right-restore_.left,
                    restore_.bottom-restore_.top,SWP_SHOWWINDOW);
                SetWindowTextW(miniButton_,L"Mini mode"); SetWindowTextW(window_, L"NTK Recorder Native");
            }
            layout(); break;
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
            SetBkColor(dc,field?colors_.inset:colors_.panel);
            if(!field) SetBkMode(dc,TRANSPARENT);
            return reinterpret_cast<LRESULT>(field?inputBrush_:GetStockObject(NULL_BRUSH));
        }
        case WM_GETMINMAXINFO: {
            auto* minmax = reinterpret_cast<MINMAXINFO*>(l);
            minmax->ptMinTrackSize = mini_ ? POINT{510,325} : POINT{640,750};
            return 0;
        }
        case WM_COMMAND: if (HIWORD(w) == BN_CLICKED) command(LOWORD(w)); return 0;
        case MM_WIM_DATA: capture(w, reinterpret_cast<WAVEHDR*>(l)); return 0;
        case WM_HSCROLL:
            if (reinterpret_cast<HWND>(l) == gain_) readMonitorVolume();
            else if (reinterpret_cast<HWND>(l) == recordingGainWidget_) readRecordingLevel();
            return 0;
        case WM_TIMER: {
            const auto value = static_cast<int>((peak_ * 100.0) / 32768.0);
            SendMessageW(meter_,PBM_SETPOS,value,0);
            std::move(history_.begin()+1,history_.end(),history_.begin());
            history_.back()=std::clamp(value,0,100);
            if (!mini_) InvalidateRect(window_,&graph_,FALSE);
            peak_ = 0;
            if (++themeTick_ >= 12) { themeTick_=0; if (theme_ == ntk::Theme::System) refreshTheme(); }
            SetWindowTextW(clippingLabel_,clipHold_ ? L"CLIPPING" : L"");
            if (clipHold_) --clipHold_;
            if (state_ == State::Ending) finishIfReady();
            if (cleanFuture_.valid() && cleanFuture_.wait_for(std::chrono::seconds(0))==std::future_status::ready) {
                const auto ok=cleanFuture_.get();
                status(ok?L"Saved original WAV and "+cleanTarget_.filename().wstring():
                    L"Could not save the cleaned copy. Your original WAV is intact.");
                updateState();
                if(closeAfterStop_)DestroyWindow(window_);
            }
            return 0;
        }
        case WM_CLOSE:
            if (cleanFuture_.valid()) {
                closeAfterStop_=true; status(L"Original WAV saved. Recorder will close after the cleaned copy.");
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
int WINAPI wWinMain(HINSTANCE instance,HINSTANCE,LPWSTR,int show) {
    int argc=0;
    if (auto argv = CommandLineToArgvW(GetCommandLineW(), &argc)) {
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
    auto window=CreateWindowExW(0,ClassName,L"NTK Recorder Native",WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT,CW_USEDEFAULT,920,790,nullptr,nullptr,instance,&app);
    if (!window) return 2;
    ShowWindow(window,show); UpdateWindow(window);
    MSG message{};
    while (GetMessageW(&message,nullptr,0,0)>0) {
        if (!IsDialogMessageW(window,&message)) { TranslateMessage(&message);DispatchMessageW(&message); }
    }
    return static_cast<int>(message.wParam);
}
