$ErrorActionPreference = 'Stop'
$build = Join-Path $PSScriptRoot 'build'
$prefix = Join-Path $build 'vorbis-static'
$components = @(
    @{ Name = 'ogg'; Source = 'libogg-1.3.6'; Hash = '5c8253428e181840cd20d41f3ca16557a9cc04bad4a3d04cce84808677fa1061' },
    @{ Name = 'vorbis'; Source = 'libvorbis-1.3.7'; Hash = 'b33cc4934322bcbf6efcbacf49e3ca01aadbea4114ec9589d1b1e9d20f72954b' }
)
# A verified public Recorder source release contains the exact upstream tarballs.
# Use it in CI to avoid stalls on the CDN; each extracted archive is also pinned below.
if ($env:GITHUB_ACTIONS -eq 'true') {
    $bundle = Join-Path $build 'verified-vorbis-source.zip'
    $bundleHash = 'a74719e7627394a2c169b26b330eb6812ee2813ded8640c0966e95be518d8399'
    if (!(Test-Path -LiteralPath $bundle)) {
        $url = 'https://github.com/exponentialdegree/ntk-recorder/releases/download/v0.1.0-native-portable.6/NTK-Recorder-Source-and-Relink.zip'
        & curl.exe --fail --location --silent --show-error --retry 1 --max-time 25 $url --output $bundle
        if ($LASTEXITCODE) { throw 'Could not download the pinned codec source bundle.' }
    }
    if ((Get-FileHash -LiteralPath $bundle -Algorithm SHA256).Hash.ToLowerInvariant() -ne $bundleHash) { throw 'Codec source bundle checksum mismatch.' }
    & tar.exe -xf $bundle -C $build libogg-1.3.6.tar.xz libvorbis-1.3.7.tar.xz
    if ($LASTEXITCODE) { throw 'Could not extract the codec archives from the pinned bundle.' }
}
foreach ($component in $components) {
    $file = "$($component.Source).tar.xz"
    $archive = Join-Path $build $file
    if (!(Test-Path -LiteralPath $archive)) {
        & curl.exe --fail --location --silent --show-error --retry 1 --max-time 30 "https://downloads.xiph.org/releases/$($component.Name)/$file" --output $archive
        if ($LASTEXITCODE) { throw "Could not download pinned $file" }
    }
    if ((Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash.ToLowerInvariant() -ne $component.Hash) { throw "Checksum mismatch: $file" }
    & tar.exe -xf $archive -C $build
    if ($LASTEXITCODE) { throw "Could not extract $file" }
    $source = Join-Path $build $component.Source
    $staging = Join-Path $build "$($component.Name)-cmake"
    & cmake -S $source -B $staging -A x64 -DBUILD_SHARED_LIBS=OFF -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DCMAKE_POLICY_DEFAULT_CMP0091=NEW -DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded "-DCMAKE_INSTALL_PREFIX=$prefix" "-DCMAKE_PREFIX_PATH=$prefix"
    if ($LASTEXITCODE) { throw "Could not configure $file" }
    & cmake --build $staging --config Release --target INSTALL --parallel 2
    if ($LASTEXITCODE) { throw "Could not build $file" }
    Copy-Item -LiteralPath (Join-Path $source 'COPYING') -Destination (Join-Path $build "$($component.Source)-COPYING.txt") -Force
}
foreach ($lib in @('ogg','vorbis','vorbisenc')) {
    if (!(Test-Path -LiteralPath (Join-Path $prefix "lib/$lib.lib"))) { throw "Missing static $lib library" }
}
