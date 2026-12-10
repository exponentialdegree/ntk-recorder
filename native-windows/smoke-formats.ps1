param([switch]$App)
$ErrorActionPreference = 'Stop'
$dir = Join-Path $env:RUNNER_TEMP ('NTKRecorderFormats-' + [guid]::NewGuid().ToString('N'))
$null = New-Item -ItemType Directory -Path $dir
$ffmpeg = & (Join-Path $PSScriptRoot 'ci-mp3-decoder.ps1')
function Assert-Decodes($file, [string]$codec) {
    $log = Join-Path $dir 'decode.log'
    $quoted = '"' + $file.FullName + '"'
    $decoder = Start-Process -FilePath $ffmpeg -ArgumentList @('-nostdin','-hide_banner','-xerror','-i',$quoted,'-map','0:a:0','-af','volumedetect','-f','null','NUL') -RedirectStandardError $log -Wait -PassThru
    $out = Get-Content -LiteralPath $log -Raw
    if ($decoder.ExitCode -ne 0 -or $out -notmatch ("Stream.*Audio: " + $codec + "\b") -or
        $out -notmatch 'mean_volume: (-?\d+(?:\.\d+)?) dB' -or [double]$Matches[1] -lt -75) {
        throw "Invalid or silent $codec output: $($file.Name)`n$out"
    }
}
Push-Location $dir
try {
    if ($App) {
        $exe = Join-Path $PSScriptRoot 'build/NTK Recorder Native.exe'
        $proc = Start-Process -FilePath $exe -ArgumentList @('--self-test-formats',('"' + $dir + '"')) -Wait -PassThru
        if ($proc.ExitCode -ne 0) { throw "Recorder's built-in AAC/Ogg export test failed: $($proc.ExitCode)" }
        if (@(Get-ChildItem -Filter '*.wav').Count -ne 1) { throw 'Recorder did not keep the original WAV' }
    } else {
        foreach ($kind in @('aac','ogg')) {
            $exe = Join-Path $PSScriptRoot "build/${kind}_export_test.exe"
            & $exe
            if ($LASTEXITCODE) { throw "Windows $kind fixture failed: $LASTEXITCODE" }
        }
    }
    $aac = @(Get-ChildItem -Filter '*.m4a')
    $ogg = @(Get-ChildItem -Filter '*.ogg')
    if ($App) { $wantAac=1; $wantOgg=1 } else { $wantAac=8; $wantOgg=6 }
    if ($aac.Count -ne $wantAac -or $ogg.Count -ne $wantOgg) { throw 'Wrong number of AAC and Ogg outputs' }
    foreach ($file in $aac) { Assert-Decodes $file 'aac' }
    foreach ($file in $ogg) { Assert-Decodes $file 'vorbis' }
    Write-Host "Verified $($aac.Count) AAC and $($ogg.Count) Vorbis files with independent decode."
} finally { Pop-Location }
