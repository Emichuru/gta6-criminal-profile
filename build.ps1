# Builds CriminalProfile.asi with Visual Studio's C++ compiler (VS 2022 or newer, "Desktop development with C++").
# Run:  powershell -ExecutionPolicy Bypass -File build.ps1
$ErrorActionPreference = 'Stop'
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
if (-not (Test-Path $vswhere)) { throw 'Visual Studio not found (vswhere.exe missing).' }
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'No Visual Studio with the C++ x64 tools found.' }
$devCmd = Join-Path $vs 'Common7\Tools\VsDevCmd.bat'
$src = Join-Path $PSScriptRoot 'src'
$out = Join-Path $PSScriptRoot 'build'
New-Item -ItemType Directory -Force $out | Out-Null
& $env:ComSpec /c "`"$devCmd`" -arch=x64 -host_arch=x64 -no_logo && cd /d `"$out`" && cl /nologo /std:c++17 /O2 /EHa /MT /LD /utf-8 /W3 `"$src\criminal_profile.cpp`" /Fe:CriminalProfile.asi"
if ($LASTEXITCODE -ne 0 -or -not (Test-Path "$out\CriminalProfile.asi")) { throw "Build failed ($LASTEXITCODE)" }
Remove-Item "$out\*.obj", "$out\*.exp", "$out\*.lib" -ErrorAction SilentlyContinue
"Built $out\CriminalProfile.asi"
