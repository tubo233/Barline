cmake_minimum_required(VERSION 3.24)
project(Barline VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreaded) # static CRT: the exe runs on a clean Windows installation
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set_property(GLOBAL PROPERTY USE_FOLDERS ON)

set(DEPS "${CMAKE_SOURCE_DIR}/build/deps/install" CACHE PATH "Prefix with the static third-party libraries (see cmake/deps)")
set(THIRD_PARTY "${CMAKE_SOURCE_DIR}/third_party" CACHE PATH "Directory filled by tools/fetch-deps.ps1")
if(NOT EXISTS "${DEPS}/lib")
    message(FATAL_ERROR "Third-party libraries missing. Run tools/fetch-deps.ps1, then build cmake/deps (see README).")
endif()

if(MSVC)
    add_compile_options(/utf-8 /W4 /MP /bigobj /wd4100 /wd4458)
    add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
endif()

# ---------------------------------------------------------------- third party
add_subdirectory("${THIRD_PARTY}/JUCE" "${CMAKE_BINARY_DIR}/JUCE" EXCLUDE_FROM_ALL)

add_library(nlohmann_json INTERFACE)
target_include_directories(nlohmann_json SYSTEM INTERFACE "${THIRD_PARTY}/json/single_include")

function(import_static name)
    add_library(${name} STATIC IMPORTED GLOBAL)
    set_target_properties(${name} PROPERTIES IMPORTED_LOCATION "${DEPS}/lib/${ARGV1}.lib")
endfunction()

import_static(dep_ogg ogg)
import_static(dep_vorbis vorbis)
import_static(dep_vorbisenc vorbisenc)
import_static(dep_vorbisfile vorbisfile)
import_static(dep_flac FLAC)
import_static(dep_opus opus)
import_static(dep_sndfile sndfile)
import_static(dep_fluidsynth libfluidsynth-3)
add_library(fluidsynth INTERFACE)
target_include_directories(fluidsynth SYSTEM INTERFACE "${DEPS}/include")
target_link_libraries(fluidsynth INTERFACE dep_fluidsynth dep_sndfile dep_vorbisenc dep_vorbis dep_flac dep_opus dep_ogg)

import_static(dep_verovio verovio)
add_library(verovio INTERFACE)
foreach(i include include/vrv libmei/dist libmei/addons external/crc external/json external/midifile/include
          external/miniz-cpp external/pugixml/src external/tuning-library/include)
    target_include_directories(verovio SYSTEM INTERFACE "${DEPS}/include/verovio/${i}")
endforeach()
target_compile_definitions(verovio INTERFACE NO_HUMDRUM_SUPPORT NO_DARMS_SUPPORT NO_PAE_SUPPORT USE_PAE_OLD_PARSER NO_ABC_SUPPORT
    NO_GABC_SUPPORT NO_RUNTIME PUGIXML_CHARCONV_FLOAT)
target_link_libraries(verovio INTERFACE dep_verovio)

# JUCE compiled once into a static library that every target shares.
add_library(bl_juce STATIC src/JuceUnity.cpp)
target_link_libraries(bl_juce
    PRIVATE
        juce::juce_audio_basics juce::juce_audio_devices juce::juce_audio_formats juce::juce_audio_utils
        juce::juce_core juce::juce_data_structures juce::juce_dsp juce::juce_events juce::juce_graphics
        juce::juce_gui_basics juce::juce_gui_extra
    PUBLIC
        dep_vorbisfile dep_vorbisenc dep_vorbis dep_flac dep_ogg
        juce::juce_recommended_config_flags)
# FLAC and Ogg Vorbis come from the same libraries that FluidSynth uses. JUCE's own copies export the same C symbols.
target_include_directories(bl_juce SYSTEM PRIVATE "${DEPS}/include")
target_compile_definitions(bl_juce
    PUBLIC
        JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_VST3_CAN_REPLACE_VST2=0 JUCE_REPORT_APP_USAGE=0
        JUCE_DISPLAY_SPLASH_SCREEN=0 JUCE_STRICT_REFCOUNTEDPOINTER=1 JUCE_USE_MP3AUDIOFORMAT=1 JUCE_STANDALONE_APPLICATION=1
        JUCE_INCLUDE_FLAC_CODE=0 JUCE_INCLUDE_OGGVORBIS_CODE=0 FLAC__NO_DLL=1
        JUCE_MODAL_LOOPS_PERMITTED=0 JUCE_WASAPI=1 JUCE_DIRECTSOUND=0 JUCE_GLOBAL_MODULE_SETTINGS_INCLUDED=1
    INTERFACE
        $<TARGET_PROPERTY:bl_juce,COMPILE_DEFINITIONS>)
target_include_directories(bl_juce SYSTEM INTERFACE $<TARGET_PROPERTY:bl_juce,INCLUDE_DIRECTORIES>)
if(MSVC)
    target_compile_options(bl_juce PRIVATE /W0)
endif()

# ---------------------------------------------------------------- our modules
# Each module directory is globbed so that adding a file needs no CMake edit.
function(bl_module name dir)
    file(GLOB_RECURSE SRCS CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/src/${dir}/*.cpp" "${CMAKE_SOURCE_DIR}/src/${dir}/*.h")
    list(FILTER SRCS EXCLUDE REGEX "/Main\\.cpp$")
    add_library(${name} STATIC ${SRCS})
    target_include_directories(${name} PUBLIC "${CMAKE_SOURCE_DIR}/src")
    target_link_libraries(${name} PUBLIC ${ARGN})
    set_target_properties(${name} PROPERTIES LINKER_LANGUAGE CXX)
endfunction()

bl_module(bl_core core nlohmann_json)
bl_module(bl_audio audio bl_core bl_juce fluidsynth)
bl_module(bl_notation notation bl_core bl_juce verovio)
bl_module(bl_library library bl_core bl_juce winhttp bcrypt)
bl_module(bl_agent agent bl_core)
bl_module(bl_app app bl_audio bl_notation bl_library bl_agent) # services shared by the window and the command line
bl_module(bl_ui ui bl_app) # components; src/ui/Main.cpp only belongs to the program

# Files the programs read at run time: <bin>/Resources
add_custom_target(resources ALL
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${DEPS}/share/verovio" "${CMAKE_BINARY_DIR}/bin/Resources/verovio"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_SOURCE_DIR}/resources/kong"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/resources/kong" "${CMAKE_BINARY_DIR}/bin/Resources/kong"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/resources/catalog.json" "${CMAKE_BINARY_DIR}/bin/Resources/catalog.json"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/docs/AGENT.md" "${CMAKE_BINARY_DIR}/bin/Resources/AGENT.md"
    VERBATIM)
function(bl_program target) # UTF-8 code page and long paths; see src/core/Paths.h
    target_sources(${target} PRIVATE "${CMAKE_SOURCE_DIR}/resources/utf8.manifest")
    add_dependencies(${target} resources)
endfunction()

# ---------------------------------------------------------------- programs
juce_add_gui_app(Barline
    PRODUCT_NAME "Barline"
    COMPANY_NAME "Barline"
    BUNDLE_ID "io.github.tubo233.barline"
    VERSION ${PROJECT_VERSION}
    ICON_BIG "${CMAKE_SOURCE_DIR}/resources/icon.png")
target_sources(Barline PRIVATE src/ui/Main.cpp)
target_link_libraries(Barline PRIVATE bl_ui)
bl_program(Barline)
set_target_properties(Barline PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")

add_executable(barline-cli src/cli/main.cpp)
target_link_libraries(barline-cli PRIVATE bl_app)
bl_program(barline-cli)

# ---------------------------------------------------------------- tests
option(BARLINE_TESTS "Build the tests" ON)
if(BARLINE_TESTS)
    enable_testing()
    list(APPEND CMAKE_PREFIX_PATH "${DEPS}")
    find_package(Catch2 3 REQUIRED)
    include(Catch)
    # One executable per module; private test material (songs, sample libraries) is found through BARLINE_TEST_DATA.
    function(bl_test module)
        file(GLOB T CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/tests/${module}/*.cpp")
        if(T)
            add_executable(test_${module} ${T})
            target_link_libraries(test_${module} PRIVATE ${ARGN} Catch2::Catch2WithMain)
            target_include_directories(test_${module} PRIVATE "${CMAKE_SOURCE_DIR}/tests")
            bl_program(test_${module})
            catch_discover_tests(test_${module} DISCOVERY_MODE PRE_TEST PROPERTIES LABELS ${module})
        endif()
    endfunction()
    bl_test(core bl_core)
    bl_test(audio bl_audio)
    bl_test(notation bl_notation)
    bl_test(library bl_library)
    bl_test(agent bl_app)
    bl_test(ui bl_ui)
endif()
