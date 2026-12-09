$ErrorActionPreference = 'Stop'
Set-Location (Join-Path $PSScriptRoot '..')
$target = 'x86_64-pc-windows-msvc'
if (-not $IsWindows) { throw 'Build this sidecar on Windows using PowerShell 7.' }
if ((python -c 'import platform; print(platform.machine())').Trim() -ne 'AMD64') {
  throw 'An x64 Python build is required.'
}
New-Item -ItemType Directory -Path '.desktop-build','src-tauri/binaries' -Force | Out-Null
python -m PyInstaller --noconfirm --clean --onefile --console --noupx --name 'ntk-recorder-engine' `
  --distpath '.desktop-build/dist' --workpath '.desktop-build/work' --specpath '.desktop-build' `
  --add-data "${PWD}/dist:dist" "${PWD}/recorder.py"
if ($LASTEXITCODE -ne 0) { throw 'PyInstaller failed.' }
# Tauri bundles the target-suffixed input beside the application without its suffix.
Copy-Item '.desktop-build/dist/ntk-recorder-engine.exe' "src-tauri/binaries/ntk-recorder-engine-${target}.exe" -Force
