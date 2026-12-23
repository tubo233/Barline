# Builds the third-party static libraries once into build/deps/install.
#   tools\dev.cmd cmake -S cmake/deps -B build/deps -G Ninja
#   tools\dev.cmd cmake --build build/deps
cmake_minimum_required(VERSION 3.24)
project(BarlineDeps NONE)
include(ExternalProject)

get_filename_component(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(TP "${ROOT}/third_party")
set(PREFIX "${CMAKE_BINARY_DIR}/install")

set(COMMON
    -DCMAKE_BUILD_TYPE=Release
    -DCMAKE_INSTALL_PREFIX=${PREFIX}
    -DCMAKE_PREFIX_PATH=${PREFIX}
    -DCMAKE_POLICY_DEFAULT_CMP0091=NEW
    -DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded
    -DCMAKE_POLICY_VERSION_MINIMUM=3.5
    -DBUILD_SHARED_LIBS=OFF
    -DBUILD_TESTING=OFF)

function(dep name)
    cmake_parse_arguments(A "" "SRC" "ARGS;DEPENDS" ${ARGN})
    ExternalProject_Add(${name}
        SOURCE_DIR "${A_SRC}"
        BINARY_DIR "${CMAKE_BINARY_DIR}/${name}"
        CMAKE_GENERATOR Ninja
        CMAKE_ARGS ${COMMON} ${A_ARGS}
        DEPENDS ${A_DEPENDS}
        BUILD_ALWAYS OFF)
endfunction()

dep(ogg SRC "${TP}/ogg" ARGS -DINSTALL_DOCS=OFF)
dep(vorbis SRC "${TP}/vorbis" DEPENDS ogg)
dep(flac SRC "${TP}/flac" DEPENDS ogg
    ARGS -DBUILD_PROGRAMS=OFF -DBUILD_EXAMPLES=OFF -DBUILD_DOCS=OFF -DINSTALL_MANPAGES=OFF -DBUILD_CXXLIBS=OFF -DWITH_OGG=ON)
dep(opus SRC "${TP}/opus" ARGS -DOPUS_BUILD_PROGRAMS=OFF -DOPUS_BUILD_TESTING=OFF -DOPUS_STATIC_RUNTIME=ON)
dep(sndfile SRC "${TP}/libsndfile" DEPENDS vorbis flac opus
    ARGS -DBUILD_PROGRAMS=OFF -DBUILD_EXAMPLES=OFF -DENABLE_CPACK=OFF -DENABLE_MPEG=OFF -DINSTALL_MANPAGES=OFF
         "-DCMAKE_C_FLAGS=/DWIN32 /D_WINDOWS /DFLAC__NO_DLL")
dep(fluidsynth SRC "${TP}/fluidsynth" DEPENDS sndfile
    ARGS -Dosal=cpp11 -Denable-aufile=OFF -Denable-dbus=OFF -Denable-jack=OFF -Denable-ladspa=OFF -Denable-midishare=OFF
         -Denable-network=OFF -Denable-oss=OFF -Denable-dsound=OFF -Denable-wasapi=OFF -Denable-waveout=OFF
         -Denable-winmidi=OFF -Denable-sdl3=OFF -Denable-pulseaudio=OFF -Denable-pipewire=OFF -Denable-readline=OFF
         -Denable-openmp=OFF -Denable-signalsmith=OFF -Denable-libsndfile=ON)
dep(verovio SRC "${ROOT}/cmake/verovio" ARGS -DVEROVIO_DIR=${TP}/verovio)
dep(catch2 SRC "${TP}/Catch2" ARGS -DCATCH_INSTALL_DOCS=OFF -DCATCH_INSTALL_EXTRAS=ON)
