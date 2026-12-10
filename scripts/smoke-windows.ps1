$ErrorActionPreference = 'Stop'
Set-Location (Join-Path $PSScriptRoot '..')
$installer = @(Get-ChildItem 'src-tauri/target/x86_64-pc-windows-msvc/release/bundle/nsis' -Filter '*-setup.exe')
if ($installer.Count -ne 1) { throw "Expected one x64 NSIS installer, found $($installer.Count)." }
$root = Join-Path $env:RUNNER_TEMP "ntk-recorder-smoke-$PID"
$install = Join-Path $root 'app'
$session = Join-Path $root 'session'
New-Item -Path $session -ItemType Directory -Force | Out-Null
$env:NTK_RECORDER_SMOKE_DIR = $session
$setup = Start-Process -FilePath $installer[0].FullName -ArgumentList "/S /D=$install" -PassThru -Wait
if ($setup.ExitCode -ne 0) { throw "Installer exited with code $($setup.ExitCode)." }
$executable = Join-Path $install 'ntk-recorder.exe'
$engine = Join-Path $install 'ntk-recorder-engine.exe'
foreach ($name in @($executable, $engine)) {
  if (-not (Test-Path $name -PathType Leaf)) { throw 'Package is missing its desktop binary or recorder engine.' }
}
$process = Start-Process -FilePath $executable -ArgumentList '--smoke-test' -PassThru
try {
  $ready = Join-Path $session 'desktop-ready.txt'
  $limit = [DateTime]::UtcNow.AddSeconds(110)
  while (-not (Test-Path $ready)) {
    if ($process.HasExited) { throw 'Desktop app exited before loading its recorder.' }
    if ([DateTime]::UtcNow -gt $limit) { throw 'The Windows WebView did not finish loading the Recorder.' }
    Start-Sleep -Milliseconds 350
  }
  $url = (Get-Content $ready -Raw).Trim()
  if ($url -notmatch '^http://127\.0\.0\.1:[0-9]+/[0-9a-f]{48}/$') { throw 'The recorder is not on its private loopback endpoint.' }
  $origin = ([Uri]$url).GetLeftPart([UriPartial]::Authority)
  $document = Invoke-WebRequest -Uri $url -TimeoutSec 10 -NoProxy
  if ($document.Content -notmatch 'Ready for the service') { throw 'Unexpected front end in the installed app.' }
  $outside = Invoke-WebRequest -Uri "$origin/api/status" -TimeoutSec 10 -NoProxy -SkipHttpErrorCheck
  if ($outside.StatusCode -ne 403) { throw 'Unscoped loopback access was not rejected.' }
  $state = Invoke-RestMethod -Uri "${url}api/status" -TimeoutSec 10 -NoProxy
  if ($state.app -ne 'ntk-recorder' -or $state.formats -notcontains 'wav') { throw 'The installed disk engine is not ready.' }
  $headers = @{ 'Origin' = $origin; 'X-Recorder-Token' = $state.token }
  $take = Invoke-RestMethod -Method Post -Uri "${url}api/start" -NoProxy -Headers $headers `
    -ContentType 'application/json' -Body '{"title":"Windows installer smoke test","rate":48000,"format":"wav"}' -TimeoutSec 10
  [byte[]]$pcm = New-Object 'byte[]' 9600
  for ($i=0; $i -lt $pcm.Length; $i+=2) { $pcm[$i] = 1 }
  $chunkHeaders = $headers.Clone()
  $chunkHeaders['X-Recorder-Id'] = $take.id
  $chunkHeaders['X-Recorder-Sequence'] = '0'
  $accepted = Invoke-RestMethod -Method Post -Uri "${url}api/chunk" -NoProxy -Headers $chunkHeaders `
    -ContentType 'application/octet-stream' -Body $pcm -TimeoutSec 10
  if ($accepted.bytes -ne $pcm.Length) { throw 'Disk writer did not acknowledge the synthetic PCM.' }
  # Deliberately leave the take open: closing the app must preserve a valid WAV and stop its engine.
  $process.Refresh()
  if (-not $process.CloseMainWindow()) { throw 'Could not close the installed desktop window.' }
  if (-not $process.WaitForExit(18000)) { throw 'Desktop app did not shut down cleanly.' }
  $stopLimit = [DateTime]::UtcNow.AddSeconds(8)
  do {
    $p = @(Get-CimInstance Win32_Process -Filter "Name = 'ntk-recorder-engine.exe'" |
      Where-Object { $_.ExecutablePath -eq $engine })
    if ($p.Count -eq 0) { break }
    Start-Sleep -Milliseconds 250
  } until ([DateTime]::UtcNow -gt $stopLimit)
  if ($p.Count -ne 0) { throw 'The bundled disk engine survived closing the app.' }
  $file = Join-Path (Join-Path $session 'recordings') $take.file
  python -c "import wave,sys; w=wave.open(sys.argv[1], 'rb'); assert w.getparams()[:4]==(1,2,48000,4800); assert w.readframes(4800)==b'\x01\x00'*4800; w.close()" $file
  if ($LASTEXITCODE -ne 0) { throw 'Closing the desktop editor did not leave valid WAV audio.' }
  $sha = (Get-FileHash $installer[0].FullName -Algorithm SHA256).Hash.ToLowerInvariant()
  "$sha  $($installer[0].Name)" | Set-Content "$($installer[0].FullName).sha256"
  Write-Host 'Windows installer, WebView startup, private disk writing and finalization passed.'
} finally {
  if (-not $process.HasExited) { Stop-Process -Id $process.Id -Force }
  Remove-Item Env:NTK_RECORDER_SMOKE_DIR -ErrorAction SilentlyContinue
}
