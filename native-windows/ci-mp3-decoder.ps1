# Test-only FFmpeg. Never included in the Recorder app or its release assets.
$ErrorActionPreference = 'Stop'
$dir = Join-Path $PSScriptRoot 'build/mp3-decoder'
$exe = Join-Path $dir 'ffmpeg-win-x86_64-v7.1.exe'
if (-not (Test-Path -LiteralPath $exe)) {
    $null = New-Item -ItemType Directory -Force $dir
    $wheel = Join-Path $dir 'imageio_ffmpeg-0.6.0-py3-none-win_amd64.whl'
    $url = 'https://files.pythonhosted.org/packages/2c/c6/fa760e12a2483469e2bf5058c5faff664acf66cadb4df2ad6205b016a73d/imageio_ffmpeg-0.6.0-py3-none-win_amd64.whl'
    & curl.exe --fail --location --silent --show-error --retry 1 --max-time 70 $url --output $wheel
    if ($LASTEXITCODE -ne 0) { throw 'Could not fetch the pinned test decoder.' }
    if ((Get-FileHash -Algorithm SHA256 -LiteralPath $wheel).Hash.ToLowerInvariant() -ne
        '02fa47c83703c37df6bfe4896aab339013f62bf02c5ebf2dce6da56af04ffc0a') { throw 'Test decoder checksum mismatch.' }
    & python -c "import sys,zipfile,pathlib; z=zipfile.ZipFile(sys.argv[1]); n=[i for i in z.namelist() if '/binaries/' in i and i.endswith('.exe')]; assert len(n)==1; pathlib.Path(sys.argv[2]).write_bytes(z.read(n[0]))" $wheel $exe
    if ($LASTEXITCODE -ne 0) { throw 'Could not extract the pinned FFmpeg binary.' }
}
(Resolve-Path -LiteralPath $exe).Path
