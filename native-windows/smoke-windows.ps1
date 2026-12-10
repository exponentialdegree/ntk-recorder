$ErrorActionPreference = 'Stop'
Set-Location $PSScriptRoot
$artifact = Get-Item -LiteralPath 'build/NTK Recorder Native.exe'
$dependencies = Get-Content 'build/native-dependencies.txt' -Raw
if ($dependencies -notmatch 'WINMM\.dll' -or $dependencies -match '(?i)WebView|WS2_32|WINHTTP|WININET|VCRUNTIME|MSVCP140') {
  throw 'Expected native system audio imports without WebView2 or networking or external C++ runtime.'
}
$base = Join-Path $env:RUNNER_TEMP "NTK native Recorder test $PID"
$appDir = Join-Path $base 'App files'
$wavDir = Join-Path $base 'Audio output'
New-Item -ItemType Directory -Path $appDir | Out-Null
$singleExe = Join-Path $appDir $artifact.Name
Copy-Item -LiteralPath $artifact.FullName -Destination $singleExe
if (@(Get-ChildItem -LiteralPath $appDir -Force).Count -ne 1) { throw 'The native app must run as one file.' }
$check = Start-Process -FilePath $singleExe -ArgumentList "--self-test `"$wavDir`"" -WorkingDirectory $base -PassThru -Wait
if ($check.ExitCode -ne 0) { throw "Native WAV test exited with $($check.ExitCode)." }
$audio = @(Get-ChildItem -LiteralPath $wavDir -Filter '*.wav')
if ($audio.Count -ne 1 -or $audio[0].Name -notmatch '^Road-Test-Session_\d{8}-\d{6}_[0-9a-f]{8}\.wav$') {
  throw 'The actual file did not retain the sanitized Take name, timestamp and WAV extension.'
}
python -c "import wave,sys,struct; f=wave.open(sys.argv[1], 'rb'); assert f.getparams()[:4]==(1,2,48000,4800); assert f.readframes(4800)==struct.pack('<h',1234)*4800; f.close()" $audio[0].FullName
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
$cleanDir = Join-Path $base 'Cleaned audio'
$cleanRun = Start-Process -FilePath $singleExe -ArgumentList "--self-test-cleanup `"$cleanDir`"" -WorkingDirectory $base -Wait -PassThru
if ($cleanRun.ExitCode -ne 0) { throw "Cleaned WAV test exited with $($cleanRun.ExitCode)." }
python -c "import sys,pathlib,wave,struct; p=pathlib.Path(sys.argv[1]); raw=list(p.glob('Road-Test-Session_*.wav')); c=list(p.glob('Processed test.wav')); assert len(raw)==len(c)==1 and not list(p.glob('*.partial')); r=wave.open(str(raw[0])); w=wave.open(str(c[0])); assert r.getparams()==w.getparams(); assert r.readframes(4800)==struct.pack('<h',1234)*4800; assert w.readframes(4800)!=struct.pack('<h',1234)*4800" $cleanDir
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
Write-Host 'Verified optional cleaned copy is separate and preserves the original WAV.'
$liveCleanDir = Join-Path $base 'Live cleanup with raw backup'
$liveCleanCheck = Start-Process -FilePath $singleExe -ArgumentList "--self-test-live-clean `"$liveCleanDir`"" -Wait -PassThru
if ($liveCleanCheck.ExitCode -ne 0) { throw "Live cleanup test exited with $($liveCleanCheck.ExitCode)." }
$decoder = & (Join-Path $PSScriptRoot 'ci-mp3-decoder.ps1')
$cleanMp3 = @(Get-ChildItem -LiteralPath $liveCleanDir -Filter '*.mp3')
if ($cleanMp3.Count -ne 1) { throw 'The actual EXE did not encode the cleaned MP3.' }
$decodedClean = Join-Path $liveCleanDir 'Decoded MP3.pcm'
& $decoder -nostdin -y -v error -xerror -i $cleanMp3[0].FullName -f s16le $decodedClean
if ($LASTEXITCODE -ne 0) { throw 'Could not independently decode the cleaned MP3.' }
& python (Join-Path $PSScriptRoot 'check-live-clean.py') $liveCleanDir
if ($LASTEXITCODE -ne 0) { throw 'Live cleaned WAV, raw backup, or MP3 content check failed.' }
$snapDir = Join-Path $base 'Live snapshot audio'
$snapRun = Start-Process -FilePath $singleExe -ArgumentList "--self-test-snapshot `"$snapDir`"" -WorkingDirectory $base -Wait -PassThru
if ($snapRun.ExitCode -ne 0) { throw "Live snapshot test exited with $($snapRun.ExitCode)." }
python -c "import sys,pathlib,wave,struct; p=pathlib.Path(sys.argv[1]); a=wave.open(str(next(p.glob('Live-take*.wav')))); b=wave.open(str(p/'Snapshot.wav')); assert a.getnframes()==1440 and b.getnframes()==480; assert a.readframes(480)==b.readframes(480)==struct.pack('<h',1234)*480; assert not list(p.glob('*.partial'))" $snapDir
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
$encodeDir = Join-Path $base 'MP3 through Recorder'
$encode = Start-Process -FilePath $singleExe -ArgumentList "--self-test-mp3 `"$encodeDir`"" -WorkingDirectory $base -Wait -PassThru
if ($encode.ExitCode -ne 0) { throw "Recorder EXE MP3 test exited with $($encode.ExitCode)." }
$decoder = & (Join-Path $PSScriptRoot 'ci-mp3-decoder.ps1')
& $decoder -nostdin -v error -xerror -i (Join-Path $encodeDir 'Recorder-128.mp3') -f null NUL
if ($LASTEXITCODE -ne 0) { throw 'The MP3 produced by the actual Recorder did not decode.' }
$gui = Start-Process -FilePath $singleExe -WorkingDirectory $base -PassThru
try {
  $visible = $false
  for ($i=0; $i -lt 50; $i++) {
    $gui.Refresh()
    if ($gui.HasExited) { throw 'Native app exited before it opened a window.' }
    if ($gui.MainWindowHandle -ne 0 -and $gui.MainWindowTitle -eq 'NTK Recorder') { $visible=$true; break }
    Start-Sleep -Milliseconds 200
  }
  if (-not $visible) { throw 'The native window did not open.' }
  Add-Type -TypeDefinition @'
using System;
using System.Text;
using System.Runtime.InteropServices;
public static class RecorderStudioCheck {
  private delegate bool Visit(IntPtr child, IntPtr extra);
  [DllImport("user32.dll")] private static extern bool EnumChildWindows(IntPtr root, Visit fn, IntPtr extra);
  [DllImport("user32.dll")] private static extern bool IsWindowVisible(IntPtr h);
  [DllImport("user32.dll", EntryPoint="SendMessageTimeoutW", CharSet=CharSet.Unicode)] private static extern IntPtr ReadLabel(IntPtr h, uint msg, UIntPtr w, StringBuilder l, uint flags, uint timeout, out UIntPtr result);
  [DllImport("user32.dll")] private static extern int GetDlgCtrlID(IntPtr h);
  [DllImport("user32.dll")] private static extern IntPtr GetParent(IntPtr h);
  [DllImport("user32.dll")] private static extern IntPtr SendMessageTimeoutW(IntPtr h, uint msg, UIntPtr w, IntPtr l, uint flags, uint timeout, out UIntPtr result);
  public static IntPtr Child(IntPtr root, string label) {
    IntPtr found=IntPtr.Zero;
    EnumChildWindows(root, (c,e) => {
      if (!IsWindowVisible(c)) return true;
      var s=new StringBuilder(200);
      UIntPtr result;
      ReadLabel(c,0x000D,new UIntPtr((uint)s.Capacity),s,2,1500,out result);
      if (s.ToString()==label) { found=c; return false; }
      return true;
    }, IntPtr.Zero);
    return found;
  }
  [StructLayout(LayoutKind.Sequential)] private struct Box { public int L,T,R,B; }
  [DllImport("user32.dll")] private static extern bool GetWindowRect(IntPtr h,out Box r);
  public static bool Portrait(IntPtr hwnd) {
    Box b; return GetWindowRect(hwnd,out b) && b.B-b.T>b.R-b.L;
  }
  public static bool Above(IntPtr top,IntPtr bottom) {
    Box t,b; return GetWindowRect(top,out t)&&GetWindowRect(bottom,out b)&&t.B<=b.T;
  }
  [StructLayout(LayoutKind.Sequential)] private struct Pt {public int X,Y;}
  [DllImport("user32.dll")] private static extern bool ClientToScreen(IntPtr hwnd,ref Pt point);
  public static bool TimerAboveMeter(IntPtr window,IntPtr timer,int meterTop) {
    var p=new Pt {Y=meterTop}; Box t;
    return ClientToScreen(window,ref p)&&GetWindowRect(timer,out t)&&p.Y-t.B>=8;
  }
  [DllImport("user32.dll")] private static extern IntPtr GetDC(IntPtr h);
  [DllImport("user32.dll")] private static extern int ReleaseDC(IntPtr h,IntPtr dc);
  [DllImport("gdi32.dll")] private static extern IntPtr SelectObject(IntPtr dc,IntPtr obj);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] private static extern int DrawText(IntPtr dc,string text,int count,ref Box b,uint format);
  public static bool TextFits(IntPtr h,string label,bool singleLine) {
    Box r;
    UIntPtr font;
    if(!GetWindowRect(h,out r) ||
       SendMessageTimeoutW(h,0x0031,UIntPtr.Zero,IntPtr.Zero,2,1500,out font)==IntPtr.Zero ||
       font==UIntPtr.Zero) return false;
    var dc=GetDC(h);
    if(dc==IntPtr.Zero) return false;
    var old=SelectObject(dc,new IntPtr(unchecked((long)font.ToUInt64())));
    try {
      int w=r.R-r.L, height=r.B-r.T;
      var measured=new Box { R=w };
      var flags=0x0400u|0x0800u|(singleLine?0x0020u:0x0010u); // CALCRECT, NOPREFIX, SINGLELINE or WORDBREAK.
      return DrawText(dc,label,-1,ref measured,flags)>0 && measured.R<=w && measured.B<=height;
    } finally { SelectObject(dc,old); ReleaseDC(h,dc); }
  }
  public static bool Click(IntPtr h) {
    if(h==IntPtr.Zero) return false;
    UIntPtr result;
    return SendMessageTimeoutW(GetParent(h),0x0111,new UIntPtr((uint)GetDlgCtrlID(h)),h,2,3500,out result)!=IntPtr.Zero;
  }
}
'@
  $window = $gui.MainWindowHandle
  function Find-RecorderControl([string] $label) {
    $control = [RecorderStudioCheck]::Child($window, $label)
    if ($control -eq [IntPtr]::Zero) { throw "Recorder control is missing: $label" }
    return $control
  }
  function Invoke-RecorderControl([string] $label) {
    if (-not [RecorderStudioCheck]::Click((Find-RecorderControl $label))) {
      throw "Recorder control did not respond: $label"
    }
  }
  if (-not [RecorderStudioCheck]::TimerAboveMeter($window,(Find-RecorderControl '00:00:00'),171)) { throw 'Main timer overlaps the live meter.' }
  Invoke-RecorderControl 'Voice First: On'
  Invoke-RecorderControl 'Voice First: Off'
  Invoke-RecorderControl 'Settings'
  $null = Find-RecorderControl 'MP3: 128 kbps'
  $null = Find-RecorderControl 'Save: MP3 + WAV'
  $null = Find-RecorderControl 'Auto disconnect: Off'
  $null = Find-RecorderControl 'Auto silence: Off'
  Invoke-RecorderControl 'Auto silence: Off'
  Invoke-RecorderControl 'Auto silence: On'
  Invoke-RecorderControl 'Silence wait: 3 s'
  $null = Find-RecorderControl 'Silence wait: 5 s'
  Invoke-RecorderControl 'Hum filter: On'
  Invoke-RecorderControl 'Hum filter: Off'
  Invoke-RecorderControl 'Auto level: On'
  Invoke-RecorderControl 'Auto level: Off'
  $null = Find-RecorderControl 'Learn generator hum'
  Invoke-RecorderControl 'Live cleanup: On'
  Invoke-RecorderControl 'Live cleanup: Off'
  # Default on a clean runner is System. A local run may have a remembered choice.
  $themeOrder = @('Theme: System', 'Theme: Light', 'Theme: Dark')
  $initial = $themeOrder | Where-Object { [RecorderStudioCheck]::Child($window, $_) -ne [IntPtr]::Zero }
  if (@($initial).Count -ne 1) { throw 'Expected a visible native theme selector.' }
  $index = [Array]::IndexOf($themeOrder, [string]$initial)
  for ($i=0; $i -lt 3; $i++) {
    Invoke-RecorderControl $themeOrder[$index]
    $index = ($index + 1) % $themeOrder.Count
    $null = Find-RecorderControl $themeOrder[$index]
  }
  Invoke-RecorderControl 'Settings'
  $null = Find-RecorderControl 'Meter: Studio Bar'
  $null = Find-RecorderControl 'Palette: Gold'
  $null = Find-RecorderControl 'Stop and save'
  Invoke-RecorderControl 'Mini mode'
  $null = Find-RecorderControl 'Standby'
  $timer = Find-RecorderControl '00:00:00'
  if (-not [RecorderStudioCheck]::TimerAboveMeter($window,$timer,116)) { throw 'Mini timer overlaps the live meter.' }
  if (-not [RecorderStudioCheck]::Portrait($window)) { throw 'Mini is not portrait.' }
  if (-not [RecorderStudioCheck]::Above($timer,(Find-RecorderControl 'Record'))) { throw 'Mini timer overlaps controls.' }
  $stop = Find-RecorderControl 'Stop'
  if (-not [RecorderStudioCheck]::TextFits($stop,'Stop',$true)) { throw 'Mini Stop caption does not fit.' }
  $null = Find-RecorderControl 'Save live copy'
  # Produces a long status without depending on a physical mic or encoding job.
  Invoke-RecorderControl 'Live cleanup: Off'
  Invoke-RecorderControl 'Live cleanup: On'
  $compact = 'Cleanup off. Earlier audio unchanged.'
  $shortStatus = Find-RecorderControl $compact
  $expand = Find-RecorderControl 'Expand'
  if (-not [RecorderStudioCheck]::TextFits($shortStatus,$compact,$false) -or
      -not [RecorderStudioCheck]::Above($stop,$shortStatus) -or
      -not [RecorderStudioCheck]::Above($shortStatus,$expand)) { throw 'Mini status is clipped or overlaps the controls.' }
  Invoke-RecorderControl 'Expand'
  $null = Find-RecorderControl 'Live cleanup off. Audio passes through from here; earlier audio is unchanged.'
  $null = Find-RecorderControl 'Stop and save'
  $null = Find-RecorderControl 'Record'
  Write-Host 'Verified native System, Light, Dark controls, live-monitor preset toggle and compact/full switching.'
  if (-not $gui.CloseMainWindow() -or -not $gui.WaitForExit(10000)) { throw 'The native window did not close cleanly.' }
} finally {
  if (-not $gui.HasExited) { $gui.Kill() }
}
$sha = (Get-FileHash -LiteralPath $artifact.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
"$sha  $($artifact.Name)" | Set-Content -LiteralPath "$($artifact.FullName).sha256"
Write-Host 'Single-EXE native window launch/close and real on-disk synthetic PCM-to-WAV passed. Physical microphone/monitor output not tested by CI.'
