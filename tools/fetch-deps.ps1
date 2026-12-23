# Clones the pinned third-party sources into third_party/. Uses HTTPS_PROXY if it is set.
$ErrorActionPreference = 'Stop'
$root = Join-Path (Split-Path $PSScriptRoot) 'third_party'
New-Item -ItemType Directory -Force $root | Out-Null
$deps = @(
    @('JUCE', 'juce-framework/JUCE', '8.0.18-security'),
    @('verovio', 'rism-digital/verovio', 'version-6.5.0'),
    @('fluidsynth', 'FluidSynth/fluidsynth', 'v2.6.4'),
    @('libsndfile', 'libsndfile/libsndfile', '1.2.2'),
    @('ogg', 'xiph/ogg', 'v1.3.6'),
    @('vorbis', 'xiph/vorbis', 'v1.3.7'),
    @('flac', 'xiph/flac', '1.5.0'),
    @('opus', 'xiph/opus', 'v1.6.1'),
    @('json', 'nlohmann/json', 'v3.12.0'),
    @('Catch2', 'catchorg/Catch2', 'v3.16.1')
)
foreach ($d in $deps) {
    $dest = Join-Path $root $d[0]
    if (Test-Path (Join-Path $dest '.git')) { Write-Host "ok  $($d[0])"; continue }
    git -c core.longpaths=true -c advice.detachedHead=false clone --quiet --depth 1 --branch $d[2] "https://github.com/$($d[1]).git" $dest
    if ($LASTEXITCODE) { throw "clone failed: $($d[0])" }
    Write-Host "new $($d[0]) $($d[2])"
}
git -C (Join-Path $root 'fluidsynth') submodule update --init --depth 1 gcem
