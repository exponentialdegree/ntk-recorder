$ErrorActionPreference = 'Stop'
$exe = (Resolve-Path "$PSScriptRoot/build/mp3_export_test.exe").Path
$dir = Join-Path $env:RUNNER_TEMP ('NTKRecorderMP3-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $dir | Out-Null
Push-Location $dir
try {
    & $exe
    if ($LASTEXITCODE -ne 0) { throw "Windows MP3 encoder fixture failed with code $LASTEXITCODE." }
    $files = @(Get-ChildItem -Filter '*.mp3')
    if ($files.Count -ne 10) { throw 'Expected two sample rates across five MP3 bitrates.' }
    $ffmpeg = & (Join-Path $PSScriptRoot 'ci-mp3-decoder.ps1')
    foreach ($file in $files) {
        & $ffmpeg -nostdin -v error -xerror -i $file.FullName -f null NUL
        if ($LASTEXITCODE -ne 0) { throw "MP3 could not be decoded: $($file.Name)" }
    }
    Write-Host 'Windows produced and independently decoded all ten expected MP3 files.'
} finally {
    Pop-Location
}
