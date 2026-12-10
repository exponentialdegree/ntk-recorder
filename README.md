# NTK Recorder | Church Audio Workspace

A browser interface with a small local launcher. Audio is written in short chunks to your hard drive while recording; it is not stored in the browser and does not upload.

## Start on Windows

1. Extract the ZIP to a normal folder.
2. Install Python 3.10+ if necessary, then double-click **Start-NTK-Recorder.cmd**. Keep the launcher and recorder tab open. Allow microphone access when you choose **Record** or **Inputs → Test microphone**.
3. **Record → Save a demo take** tests audio, disk and export without using your microphone. The output path is shown in **Settings** (normally Music → NTK Recordings).
4. Optional: install a trusted build of FFmpeg and put its executable on PATH, then restart the launcher. With the applicable encoders available, **MP3 128 kbps** is the default. MP3 rates: 64/96/128/160/192/224/256/320 kbps. Other choices: WAV, AAC (.m4a), OGG/Vorbis and FLAC. WAV is the fallback when FFmpeg isn't installed. WAV is written during the take and kept as a safety copy; compressed outputs are created on the same drive after you stop. APE is not implemented.
5. For a custom folder, run `py -3 recorder.py --open --folder "D:\Recordings"` from the extracted directory. On Linux/macOS the entry point is `python3 recorder.py --open`.

## Phone, tablet, desktop and Mini mode

**Settings → Window layout → Auto** follows the available width as you resize. **Phone**, **Tablet** and **Desktop** let you try the layouts; the interface never widens a small screen. On narrow windows the menu becomes a horizontally scrollable row. The private hosted preview is for the layout, audio demo and mixer demo, not microphone recording to a phone's files.

**Mini mode** keeps recording status, timer, meter and controls. In a desktop browser with Document Picture-in-Picture (for example Chrome), it opens a small always-on-top window. Drag its title bar anywhere on your desktop. **Expand** or closing the floating window returns to the recorder; neither stops the take. Keep the original tab and launcher open. If a browser blocks pop-outs, drag the **Move** grip inside the page. Keyboard: focus the grip and use arrow keys (Shift for larger steps, Home to reset). A native Windows app and actual phone recording are not included.

## At a church

- For separate control of lead, translator, backing singers, drums and instruments, ask the sound operator for separate USB input channels and how they are numbered. In **Inputs**, select **Separate mixer channels** and assign those channels. Test this on the church's equipment before you rely on it. Some Windows drivers and browsers expose only one mixed feed.
- Live mixer presets change the saved **mono mix**. **Voice Priority** brings the band down as the selected focus mic speaks. **Lead Only** and **Lead + Backing** need separate inputs. The sample-channel demo lets you hear the faders change before connecting equipment.
- A single mixed feed may be recorded as-is, or with the EQ and generator-hum filter. This version does not separate already-mixed sounds or save untouched separate inputs. Generator cleanup is for steady 50 Hz hum and related tones, not every generator sound.
- **Visualizers:** level meters with peak hold, waveform, spectrum bars, spectrogram and circular spectrum. The display does not change the recording.
- Keep the page open while recording. If closing a take was interrupted, **Settings → Close interrupted take** keeps the WAV confirmed on disk and clears the active session. Do not open two recording tabs in the same launcher.

## Verification

`python -m unittest -v` checks incremental WAV writes and recovery, request scope, format validation and optional real compressed codecs (with FFmpeg and ffprobe). This prototype has been browser-tested with the synthetic demo, including pause, resume and saving while in Mini mode. A physical church USB desk and the owner's Windows hardware have not been tested.

## Native Windows desktop installer (x64)

The **Windows installer (NTK Recorder)** GitHub Actions workflow builds a
per-user Windows 10/11 x64 installer, checks it after a silent test install,
and publishes a downloadable workflow artifact with an SHA-256 checksum.
When that workflow has passed, extract the Actions ZIP and run the
**NTK Recorder … x64 … setup.exe** file. The installer is unsigned; Windows may
display an unknown-publisher warning. Only run files whose origin and checksum you
trust. It includes the Recorder engine, Python runtime, and Microsoft's offline
WebView2 runtime installer; the person using the finished installer does not
need to install developer tools. The current release package does **not** bundle
FFmpeg: WAV works without it, and the editor exposes additional audio formats only
if it detects FFmpeg and the relevant encoders.

Open **NTK Recorder** from Start, choose **Test microphone**, and allow microphone
access if prompted. To save a test with no microphone input, use **Record demo to
disk**. Recordings are saved under **Music → NTK Recordings** (or the app data
folder when Windows does not provide a Music folder). **Mini mode** resizes the
same live window, keeps it above other windows, and has a **Move** grip and an
**Expand** button; the capture is not transferred to another tab or window.
Closing the app attempts to drain pending audio first; already acknowledged WAV
chunks are preserved if closing is forced or a compressed export is interrupted.

### What the Windows CI check proves

The workflow starts the installed Windows WebView, verifies real same-machine
recording by writing and decoding known PCM, verifies unscoped requests are
rejected, closes the native window, and checks that its recorder engine exits.
It does not substitute for a hands-on microphone, audio-device selector, or
native Mini/drag check on the intended Windows PC.

### Rebuild from source on an x64 Windows development machine

Use PowerShell 7, the [Tauri Windows prerequisites](https://v2.tauri.app/start/prerequisites/)
including Rust stable and the Visual Studio C++ tools, Python 3.12 x64, and Node 22.

```powershell
python -m pip install 'pyinstaller==6.16.0'
./scripts/build-recorder-sidecar.ps1
npm exec --yes --package '@tauri-apps/cli@2.13.0' -- tauri build --target x86_64-pc-windows-msvc
```

Installer: `src-tauri/target/x86_64-pc-windows-msvc/release/bundle/nsis/`.
The app keeps the existing browser interface. In desktop mode the wrapper starts
its bundled engine only on loopback, on a fresh port and a private random URL.
No browser extension, network share, cloud service, or enabled Tauri shell
command is required. The browser launcher remains available as a separate option.

Components: [Tauri](https://github.com/tauri-apps/tauri),
[CPython license](https://docs.python.org/3/license.html),
[PyInstaller license/exception](https://pyinstaller.org/en/stable/license.html),
[Microsoft WebView2 distribution](https://learn.microsoft.com/en-us/microsoft-edge/webview2/concepts/distribution).
