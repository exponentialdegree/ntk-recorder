# NTK Recorder Native for Windows

This is the first native vertical slice, separate from the tested Windows installer
preview. The current native source uses a real Win32 window and Windows Multimedia
(WinMM) devices. It does not start a browser, use WebView2, accept HTTP requests,
start a server, or use localhost/IP for its window, recording or monitoring.
No Python, Rust, Node or FFmpeg runtime is needed by this executable.

## First-run workflow

1. Run **NTK Recorder Native.exe** directly on Windows x64. No installation or
   elevated permissions are required. Only use a verified file; unsigned preview
   builds may show an unknown-publisher warning.
2. Open **Settings** and choose an input: Windows default, USB microphone,
   audio interface or Line In if the device appears. Change **Take name** if
   useful or leave **Voice take**. Each recording adds a timestamp and unique ID.
3. **Record**, **Pause/Resume**, then **Stop and save**. Use **Open recording
   folder** to see the WAV. The default is **Music → NTK Recordings** on the
   current user's Windows profile, with a local application-data fallback.
4. **Recording level** controls the sound written to the WAV, not the Windows mic's
   system volume. It starts at **100%**. Watch the meter and lower the level if
   **CLIPPING** appears. If it still clips, turn down the mic or audio interface.
5. To hear the input while recording, connect **headphones** and turn on
   **Listen while recording**, which is off by default. **Headphone volume**
   changes only the copy played to the Windows default output. It follows the
   recording level but never changes the file. The app drops stale monitoring
   packets instead of slowing recording. Pause/stop turns off playback; resume
   starts it if the checkbox is still selected. Audio hardware adds latency.
6. **Mini mode** makes the same real window always-on-top. Drag the title bar
   to move it. **Expand** restores the prior window. The recording stays active.

This slice writes mono 16-bit PCM WAV at 48 kHz where supported or 44.1 kHz.
The selected input, at the chosen recording level, is recorded: there is no digital mix, driver loopback,
multi-track separation or compressed-output parity yet. To avoid feedback, do
not monitor a mic into speakers feeding that same mic. If the output cannot
start or fails while playing, the app disables monitoring and continues writing
the WAV. The original WebView2 installer remains separate and unchanged.

## Build and verification

On Windows x64 with Visual Studio 2022 and its C++ desktop development workload,
run `native-windows\build.cmd`. It tests the PCM/WAV header, Take name and
separate recording and headphone gain, then static-links the app's C++ runtime into the GUI binary.
The only file to run is `native-windows\build\NTK Recorder Native.exe`.

The **Windows native Recorder EXE** workflow checks the OS DLL dependencies,
starts the actual GUI from a path with spaces containing only the EXE, closes it,
and verifies a separate synthetic PCM-to-WAV run of that same EXE. It does not
simulate a physical microphone, USB audio interface, headphones or timing through
the device drivers. Before any wider release, record a real one-minute hardware
take, listen through headphones, confirm monitor volume does not affect the WAV,
then test pause/resume, Mini movement and close while recording.

## Studio refresh

The large timer, signal history, mint/coral accents and smaller Mini view bring the
approved web studio design into native Win32. Input history shows measured peaks,
not a simulated spectrum. Settings holds Theme (System → Light → Dark), take name
and input. System is the default and follows Windows app appearance; high contrast
uses Windows colors. The chosen theme stays on the current PC.

Voice First is on by default for **headphone monitoring**; headphones are off
until requested. It applies a rumble filter, gentle speech presence and peak
control to the listening copy, never the saved PCM. The Recording level slider
still sets the saved WAV gain. Voice First is not source or speaker separation.
The studio refresh continues to record WAV; format options are forthcoming.

Settings also includes monitoring-only **Hum filter** and **Auto level**.
Hum targets steady tones around 50, 100 and 150 Hz, not every generator,
room noise or drum hit. Auto level is bounded and avoids sustained gain on
very low signal levels. It reacts to the mixed input, not an isolated speaker.
Both controls start on for the headphone copy; headphones remain off until
requested. You can turn each control off during recording. The saved WAV
continues to use the Recording level slider and excludes these filters.

For the same cleanup in a saved file, turn on **Save cleaned copy** in
Settings. Recorder completes the original first and then writes a new
`-Clean.wav` beside it, using the Voice First/Hum/Auto level settings selected
at Stop for the entire copy. The status says when that copy is ready.
A failed conversion never replaces the original, and existing output is never
overwritten. This option uses extra disk space and starts off.

## Live cleanup and WAV backup

On the native version with live cleanup, **Settings → Learn generator hum**
listens to the selected input for about two seconds without saving a take.
Let the generator run normally and keep speech and music quiet while it learns.
Then press **Record**. If the input changes, calibrate again. When the hum
changes during a take, Settings → Relearn generator applies to subsequent
audio; it cannot retroactively change what was already written.

**Live cleanup** starts On. The original WAV is unfiltered (the recording level
still applies) and is written directly to disk throughout the take. Recorder
also writes a separate, short-delay cleaned WAV in the recovery folder while
recording. **Save live copy** saves a playable copy of that cleaned track when
it is active. On Stop, the selected MP3 (128 kbps by default) export
is encoded from the cleaned track; after a successful export the working cleaned
WAV is removed. If export fails or power is lost, look in **Live cleanup
recovery** for the partial or completed cleaned WAV. The original stays beside
the compressed file. **WAV only** keeps raw audio only. Switch **Live cleanup**
on or off during a take; the compressed track uses the setting from that point
forward, and earlier audio stays unchanged. Each switch records its exact position
in the matching input-events CSV.
The live filter reduces learned steady noise; it cannot reliably isolate a
speaker from loud instruments or suppress every kind of background sound.

AAC/Ogg are experimental and excluded from the default release. To run local
codec tests, set `NTK_EXTRA_FORMATS=1` before building. Ogg uses the Xiph.org libogg and libvorbis libraries. See their COPYING
notices in the corresponding source/relink bundle. AAC uses Windows Media
Foundation; if your Windows edition lacks the codec, the raw WAV is still kept.
