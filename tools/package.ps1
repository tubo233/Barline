<#
.SYNOPSIS
  Collects the built programs into a folder that runs on any Windows 10/11 x64 machine, and zips it.
.EXAMPLE
  tools\package.ps1 -SoundFont "D:\sounds\MS Basic.sf3"
.NOTES
  Build first: tools\dev.cmd cmake --build --preset release
  -SoundFont is the General MIDI SoundFont that plays by default. Its licence must allow redistribution; a text file
  "<name>_License.md" next to it is copied along. Without the parameter, Sounds\ stays empty and the user picks one.
#>
param(
    [string] $SoundFont = "",
    [string] $BuildDir = "$PSScriptRoot\..\build\release",
    [string] $OutDir = "$PSScriptRoot\..\dist",
    [string] $ThirdParty = "$PSScriptRoot\..\third_party",
    [switch] $NoZip
)
$ErrorActionPreference = "Stop"
$root = (Resolve-Path "$PSScriptRoot\..").Path
$version = [regex]::Match((Get-Content "$root\CMakeLists.txt" -Raw), 'project\(Barline VERSION ([\d.]+)').Groups[1].Value
$name = "Barline-$version-win64"
$target = Join-Path $OutDir $name

foreach ($exe in "Barline.exe", "barline-cli.exe") {
    if (-not (Test-Path "$BuildDir\bin\$exe")) { throw "Missing $exe. Build first: tools\dev.cmd cmake --build --preset release" }
}

if (Test-Path $target) { Remove-Item -Recurse -Force $target } # only ever a folder made by this script
New-Item -ItemType Directory -Force "$target\Sounds", "$target\Licenses" | Out-Null

Copy-Item "$BuildDir\bin\Barline.exe", "$BuildDir\bin\barline-cli.exe" $target
Copy-Item -Recurse "$BuildDir\bin\Resources" $target
Copy-Item "$root\README.md" $target
Copy-Item "$root\LICENSE" "$target\Licenses\Barline (MIT).txt"
if (Test-Path "$root\docs\AGENT.md") {
    New-Item -ItemType Directory -Force "$target\docs" | Out-Null
    Copy-Item "$root\docs\AGENT.md" "$target\docs"
    Copy-Item -Recurse "$root\docs\images" "$target\docs" # shown by the README
}

$licenses = [ordered]@{
    "JUCE" = "JUCE\LICENSE.md"; "Verovio (LGPL-3.0)" = "verovio\COPYING.LESSER"; "GPL-3.0" = "verovio\COPYING"
    "FluidSynth (LGPL-2.1)" = "fluidsynth\LICENSE"; "libsndfile (LGPL-2.1)" = "libsndfile\COPYING"
    "libogg (BSD)" = "ogg\COPYING"; "libvorbis (BSD)" = "vorbis\COPYING"; "FLAC (BSD)" = "flac\COPYING.Xiph"
    "Opus (BSD)" = "opus\COPYING"; "nlohmann-json (MIT)" = "json\LICENSE.MIT"
}
foreach ($entry in $licenses.GetEnumerator()) {
    $source = Join-Path $ThirdParty $entry.Value
    if (-not (Test-Path $source)) { throw "Licence text missing: $source" }
    Copy-Item $source "$target\Licenses\$($entry.Key).txt"
}

if ($SoundFont) {
    $file = Get-Item $SoundFont
    Copy-Item $file.FullName "$target\Sounds"
    $text = Join-Path $file.DirectoryName "$($file.BaseName)_License.md"
    if (-not (Test-Path $text)) { throw "Licence of the SoundFont missing: $text" }
    Copy-Item $text "$target\Licenses\$($file.BaseName) SoundFont.md"
}

$size = (Get-ChildItem -Recurse $target | Measure-Object Length -Sum).Sum / 1MB
"{0}: {1:N1} MB" -f $target, $size
if (-not $NoZip) {
    Compress-Archive -Force -Path $target -DestinationPath "$target.zip"
    "{0}.zip: {1:N1} MB" -f $target, ((Get-Item "$target.zip").Length / 1MB)
}
