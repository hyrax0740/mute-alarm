# SPDX-License-Identifier: GPL-2.0-or-later
# Gets what the build needs into .deps: the OBS headers (from the official repository) and import libraries made from
# an OBS installation. Without -ObsDir, a portable OBS (224 MB) is downloaded and its checksum is checked.
# It is renamed to obs-test.exe, so that plugin updaters which look for obs64.exe leave it alone.
param([string]$ObsDir)
$ErrorActionPreference = 'Stop'
$tag = '33.0.1'
$commit = '65c320b46e1af5c7a555161aea6182cdf7a8c524'
$zipHash = '0d9436451c2d772b33428e3fdae9776f071895c335de17283176306fb72651d3'
$deps = Join-Path (Split-Path $PSScriptRoot) '.deps'
New-Item -ItemType Directory -Force $deps, "$deps\include", "$deps\lib" | Out-Null

$src = "$deps\obs-src"
if (-not (Test-Path "$src\.git")) {
    git clone --quiet --depth 1 --filter=blob:none --no-checkout -c advice.detachedHead=false --branch $tag https://github.com/obsproject/obs-studio.git $src
    if ($LASTEXITCODE) { throw 'Could not download the OBS headers' }
}
git -C $src sparse-checkout set --no-cone '/libobs/**/*.h' '/libobs/**/*.hpp' '/frontend/api/*.h' '/COPYING'
git -C $src checkout --quiet
if ((git -C $src rev-parse HEAD) -ne $commit) { throw "The OBS headers are not the expected commit $commit" }
@'
#pragma once
#define OBS_DATA_PATH ""
#define OBS_PLUGIN_PATH ""
#define OBS_PLUGIN_DESTINATION ""
#define OBS_RELEASE_CANDIDATE 0
#define OBS_BETA 0
'@ | Set-Content -Encoding ascii "$deps\include\obsconfig.h"

if (-not $ObsDir) {
    $ObsDir = "$deps\obs-test"
    if (-not (Test-Path "$ObsDir\bin\64bit\obs-test.exe")) {
        $zip = "$deps\obs-portable.zip"
        if (-not (Test-Path $zip)) {
            curl.exe -L --fail -o $zip "https://github.com/obsproject/obs-studio/releases/download/$tag/OBS-Studio-$tag-Windows-x64.zip"
            if ($LASTEXITCODE) { throw 'Could not download OBS' }
        }
        if ((Get-FileHash $zip -Algorithm SHA256).Hash -ne $zipHash) { throw 'The OBS download has the wrong checksum' }
        Expand-Archive $zip $ObsDir -Force
        Rename-Item "$ObsDir\bin\64bit\obs64.exe" obs-test.exe
        Remove-Item $zip
    }
}

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'Visual Studio with the C++ tools was not found' }
$tools = Get-ChildItem "$vs\VC\Tools\MSVC\*\bin\Hostx64\x64" | Sort-Object { [version]$_.FullName.Split('\')[-4] } | Select-Object -Last 1
foreach ($name in 'obs', 'obs-frontend-api') {
    $exports = & "$($tools.FullName)\dumpbin.exe" /nologo /exports "$ObsDir\bin\64bit\$name.dll" |
        ForEach-Object { if ($_ -match '^\s+\d+\s+[0-9A-F]+\s+[0-9A-F]{8}\s+(\S+)') { $Matches[1] } }
    if (-not $exports) { throw "No exports found in $name.dll" }
    @("LIBRARY $name", 'EXPORTS') + ($exports | ForEach-Object { "  $_" }) | Set-Content -Encoding ascii "$deps\lib\$name.def"
    & "$($tools.FullName)\lib.exe" /nologo /machine:x64 "/def:$deps\lib\$name.def" "/out:$deps\lib\$name.lib" | Out-Null
    if ($LASTEXITCODE) { throw "Could not make $name.lib" }
    "$name.lib: $($exports.Count) functions"
}
