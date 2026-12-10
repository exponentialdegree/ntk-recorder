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
#include <cstdint>
#include <cstdlib>
#include <cwchar>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include "wav_core.hpp"

#pragma comment(lib,"winmm.lib")
#pragma comment(lib,"comctl32.lib")
#pragma comment(lib,"shell32.lib")
#pragma comment(lib,"ole32.lib")
#pragma comment(lib,"uuid.lib")
#pragma comment(lib,"user32.lib")
#pragma comment(lib,"gdi32.lib")

namespace fs = std::filesystem;
using byte = uint8_t;
constexpr wchar_t ClassName[] = L"NTKRecorderNativeWin32";
enum IDs { Record = 101, Pause, Stop, Settings, Mini, OpenFolder, Listen, MonitorLevel, RecordingLevel };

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
    bool offer(const int16_t* source, unsigned count, unsigned gain) {
        if (!output_) return false;
        if (!count || !gain) return true;
        for (auto& block : pool_) {
            if (!block.prepared || (block.header.dwFlags & WHDR_INQUEUE)) continue;
            const unsigned n = std::min(count,ntk::ChunkSamples);
            for (unsigned i=0; i<n; ++i) block.pcm[i]=ntk::monitorSample(source[i],gain);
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
         recordingLabel_ = nullptr, recordingGainWidget_ = nullptr, clippingLabel_ = nullptr;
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

    void status(const std::wstring& message) { SetWindowTextW(status_, message.c_str()); }
    void updateState() {
        const bool idle = state_ == State::Idle;
        EnableWindow(record_, idle && !folder_.empty());
        EnableWindow(name_, idle);
        EnableWindow(input_, idle);
        EnableWindow(pause_, state_ == State::Running || state_ == State::Paused);
        EnableWindow(stop_, state_ == State::Running || state_ == State::Paused);
        SetWindowTextW(pause_, state_ == State::Paused ? L"Resume" : L"Pause");
        SetWindowTextW(stateLabel_, state_ == State::Running ? L"RECORDING"
            : state_ == State::Paused ? L"PAUSED" : state_ == State::Ending ? L"SAVING" : L"STANDBY");
    }
    HWND widget(const wchar_t* cls, const wchar_t* text, DWORD style, int id = 0, HFONT font = nullptr, DWORD ex = 0) {
        auto child = CreateWindowExW(ex, cls, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 1, 1, window_,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
        if (child) SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(font ? font : normalFont_), TRUE);
        return child;
    }
    void monitorUnavailable() {
        listenRequested_ = false;
        SendMessageW(listen_,BM_SETCHECK,BST_UNCHECKED,0);
        monitor_.close();
        status(L"Monitoring is unavailable on the default Windows output. Disk recording continues.");
    }
    void toggleListening() {
        listenRequested_ = SendMessageW(listen_,BM_GETCHECK,0,0) == BST_CHECKED;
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
        updateState();
        if (closeAfterStop_) DestroyWindow(window_);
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
                    && !monitor_.offer(iter->samples.data(),length/2u,monitorGain_)) monitorUnavailable();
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
        if (state_ != State::Idle || folder_.empty()) return;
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
    }

    void initialize(HWND window) {
        window_ = window;
        auto root = knownFolder(FOLDERID_Music);
        if (root.empty()) root = knownFolder(FOLDERID_LocalAppData);
        if (!root.empty()) folder_ = root / L"NTK Recordings";
        auto font = [](int height, int weight) {
            return CreateFontW(-height, 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
        };
        normalFont_ = font(17, FW_NORMAL); headingFont_ = font(33, FW_SEMIBOLD); clockFont_ = font(42, FW_SEMIBOLD);
        brand_ = widget(L"STATIC", L"NTK RECORDER  /  NATIVE WINDOWS", 0);
        title_ = widget(L"STATIC", L"Ready for the service.", 0, 0, headingFont_);
        subtitle_ = widget(L"STATIC", L"Record a microphone or line input directly to a WAV.", 0);
        stateLabel_ = widget(L"STATIC", L"STANDBY", 0);
        elapsed_ = widget(L"STATIC", L"00:00:00", 0, 0, clockFont_);
        record_ = widget(L"BUTTON", L"Record", WS_TABSTOP | BS_DEFPUSHBUTTON, Record);
        pause_ = widget(L"BUTTON", L"Pause", WS_TABSTOP | BS_PUSHBUTTON, Pause);
        stop_ = widget(L"BUTTON", L"Stop and save", WS_TABSTOP | BS_PUSHBUTTON, Stop);
        settings_ = widget(L"BUTTON", L"Settings", WS_TABSTOP | BS_PUSHBUTTON, Settings);
        miniButton_ = widget(L"BUTTON", L"Mini mode", WS_TABSTOP | BS_PUSHBUTTON, Mini);
        folderButton_ = widget(L"BUTTON", L"Open recording folder", WS_TABSTOP | BS_PUSHBUTTON, OpenFolder);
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
        listen_ = widget(L"BUTTON", L"Listen while recording", WS_TABSTOP | BS_AUTOCHECKBOX, Listen);
        warning_ = widget(L"STATIC", L"Use headphones to avoid feedback. Output: Windows default.", SS_LEFT);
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
        SetTimer(window_, 1, 120, nullptr);
        layout();
        updateState();
    }
    void layout() {
        if (!elapsed_) return;
        RECT client{}; GetClientRect(window_, &client);
        const int w = std::max(410, static_cast<int>(client.right)), pad = mini_ ? 12 : 24;
        auto move = [](HWND h,int x,int y,int width,int height) { if (h) MoveWindow(h,x,y,width,height,TRUE); };
        auto show = [](HWND h,bool visible) { ShowWindow(h, visible ? SW_SHOW : SW_HIDE); };
        for (auto h : {brand_,title_,subtitle_,folderLabel_,folderButton_,settings_}) show(h,!mini_);
        for (auto h : {label_, name_, inputLabel_, input_}) show(h,!mini_&&settingsOpen_);
        move(brand_,pad,18,w-2*pad,24); move(title_,pad,51,w-2*pad,48); move(subtitle_,pad,104,w-2*pad,26);
        const int base = mini_ ? 6 : 152;
        move(stateLabel_,pad,base,w-2*pad,22); move(elapsed_,pad,base+25,w-2*pad,60);
        move(record_,pad,base+89,87,35); move(pause_,pad+95,base+89,83,35);
        move(stop_,pad+186,base+89,111,35); move(miniButton_,mini_?pad+305:w-pad-94,mini_?base+89:17,93,35);
        move(meter_,pad,base+130,w-2*pad,13);
        move(recordingLabel_,pad,base+151,169,25);
        move(recordingGainWidget_,pad+176,base+149,w-2*pad-286,29);
        move(clippingLabel_,w-pad-105,base+151,105,24);
        move(listen_,pad,base+189,170,25);
        move(gainLabel_,pad+175,base+190,174,25);
        move(gain_,pad+349,base+188,w-2*pad-349,28);
        move(warning_,pad,base+219,w-2*pad,42);
        move(status_,pad,base+262,w-2*pad,45);
        if (!mini_) {
            move(settings_,w-pad-185,17,82,35); move(folderLabel_,pad,base+306,w-2*pad,30);
            move(folderButton_,pad,base+339,181,34);
            move(label_,pad,base+384,100,24); move(name_,pad+109,base+382,std::min(365,w-2*pad-109),29);
            move(inputLabel_,pad,base+425,100,24); move(input_,pad+109,base+422,std::min(365,w-2*pad-109),180);
        }
    }
    void command(int id) {
        switch (id) {
        case Record: start(); break;
        case Stop: stop(); break;
        case Pause: pause(); break;
        case Listen: toggleListening(); break;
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
                SetWindowPos(window_, HWND_TOPMOST, restore_.left, restore_.top, 540, 370, SWP_SHOWWINDOW);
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
        case WM_GETMINMAXINFO: {
            auto* minmax = reinterpret_cast<MINMAXINFO*>(l);
            minmax->ptMinTrackSize = mini_ ? POINT{490,349} : POINT{620,675};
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
            peak_ = peak_ * 2 / 3;
            SetWindowTextW(clippingLabel_,clipHold_ ? L"CLIPPING" : L"");
            if (clipHold_) --clipHold_;
            if (state_ == State::Ending) finishIfReady();
            return 0;
        }
        case WM_CLOSE:
            if (state_ == State::Idle) DestroyWindow(window_);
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
int WINAPI wWinMain(HINSTANCE instance,HINSTANCE,LPWSTR,int show) {
    int argc=0;
    if (auto argv = CommandLineToArgvW(GetCommandLineW(), &argc)) {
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
        CW_USEDEFAULT,CW_USEDEFAULT,760,725,nullptr,nullptr,instance,&app);
    if (!window) return 2;
    ShowWindow(window,show); UpdateWindow(window);
    MSG message{};
    while (GetMessageW(&message,nullptr,0,0)>0) {
        if (!IsDialogMessageW(window,&message)) { TranslateMessage(&message);DispatchMessageW(&message); }
    }
    return static_cast<int>(message.wParam);
}
