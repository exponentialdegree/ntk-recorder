param([string]$SourceArchive = '')
$ErrorActionPreference = 'Stop'
Set-Location $PSScriptRoot
$build = Join-Path $PSScriptRoot 'build'
$null = New-Item -ItemType Directory -Force $build
$sha = 'ddfe36cab873794038ae2c1210557ad34857a4b6bdc515785d1da9e175b1da1e'
$archive = Join-Path $build 'lame-3.100.tar.gz'
if ($SourceArchive) { Copy-Item -LiteralPath $SourceArchive -Destination $archive -Force }
if (-not (Test-Path -LiteralPath $archive)) {
  $url = 'https://deb.debian.org/debian/pool/main/l/lame/lame_3.100.orig.tar.gz'
  & curl.exe --fail --location --silent --show-error --max-time 60 $url --output $archive
  if ($LASTEXITCODE -ne 0) { throw 'Could not download the pinned LAME source.' }
}
# Accept a modified archive only on an explicit local relink, never builds on CI.
if ((Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash.ToLowerInvariant() -ne $sha -and
    (-not $SourceArchive -or $env:GITHUB_ACTIONS)) { throw 'LAME source checksum mismatch.' }
$source = Join-Path $build 'lame-3.100'
$objects = Join-Path $build 'lame-objects'
$null = New-Item -ItemType Directory -Force $objects
& tar.exe -xzf $archive -C $build
if ($LASTEXITCODE -ne 0) { throw 'Could not extract LAME source.' }
Copy-Item -LiteralPath (Join-Path $source 'configMS.h') -Destination (Join-Path $objects 'config.h') -Force
$include = Join-Path $source 'include'
$libsrc = Join-Path $source 'libmp3lame'
$unitNames = @('VbrTag','bitstream','encoder','fft','gain_analysis','id3tag','lame','newmdct','presets','psymodel','quantize','quantize_pvt','reservoir','set_get','tables','takehiro','util','vbrquantize','version','mpglib_interface','vector/xmm_quantize_sub')
$compiled = @()
foreach ($name in $unitNames) {
  $obj = Join-Path $objects "$(Split-Path -Leaf $name).obj"
  & cl.exe /nologo /c /O2 /MT /TC /DHAVE_CONFIG_H /D_CRT_SECURE_NO_WARNINGS /DWIN32 '/DFLOAT8=float' /DREAL_IS_FLOAT=1 "/I$objects" "/I$include" "/I$libsrc" "/Fo$obj" (Join-Path $libsrc "$name.c")
  if ($LASTEXITCODE -ne 0) { throw "Could not compile LAME $name." }
  $compiled += $obj
}
& lib.exe /nologo /MACHINE:X64 "/OUT:$build\libmp3lame-static.lib" @compiled
if ($LASTEXITCODE -ne 0) { throw 'Could not build the static LAME library.' }
Copy-Item -LiteralPath (Join-Path $source 'COPYING') -Destination (Join-Path $build 'LAME-COPYING.txt') -Force
