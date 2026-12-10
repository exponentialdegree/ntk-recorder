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
$gui = Start-Process -FilePath $singleExe -WorkingDirectory $base -PassThru
try {
  $visible = $false
  for ($i=0; $i -lt 50; $i++) {
    $gui.Refresh()
    if ($gui.HasExited) { throw 'Native app exited before it opened a window.' }
    if ($gui.MainWindowHandle -ne 0 -and $gui.MainWindowTitle -eq 'NTK Recorder Native') { $visible=$true; break }
    Start-Sleep -Milliseconds 200
  }
  if (-not $visible) { throw 'The native window did not open.' }
  if (-not $gui.CloseMainWindow() -or -not $gui.WaitForExit(10000)) { throw 'The native window did not close cleanly.' }
} finally {
  if (-not $gui.HasExited) { $gui.Kill() }
}
$sha = (Get-FileHash -LiteralPath $artifact.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
"$sha  $($artifact.Name)" | Set-Content -LiteralPath "$($artifact.FullName).sha256"
Write-Host 'Single-EXE native window launch/close and real on-disk synthetic PCM-to-WAV passed. Physical microphone/monitor output not tested by CI.'
