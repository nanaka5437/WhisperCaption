cmake_minimum_required(VERSION 3.21)
project(WhisperCaption LANGUAGES C CXX)

if(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "WhisperCaption supports 64-bit Windows (x64) only.")
endif()

set(WHISPER_CPP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/whisper.cpp" CACHE PATH
    "whisper.cpp source tree (default: the git submodule)")
option(WHISPERCAPTION_BUILD_TESTS "Build the integration test host" ON)
set(WHISPERCAPTION_TEST_MODEL "" CACHE FILEPATH
    "ggml model for the ctest integration test (e.g. ggml-tiny.bin). Empty: no test.")
# speech.cpp (https://github.com/nyosegawa/speech.cpp) runs Parakeet with
# Silero VAD. Its release archive for Windows (speech-<version>-windows-x64-vulkan.zip),
# extracted, has speech.h, speech.lib and the DLLs. Empty: built without it.
set(SPEECH_CPP_DIR "" CACHE PATH "Extracted speech.cpp release for Windows x64. Empty: no Parakeet engine.")
set(WHISPERCAPTION_TEST_SPEECH_MODEL "" CACHE FILEPATH
    "speech.cpp recognition model for the ctest integration test (e.g. parakeet-tdt_ctc-0.6B-ja-Q8_0.gguf). Empty: no test.")
set(WHISPERCAPTION_TEST_SPEECH_VAD "" CACHE FILEPATH "Silero VAD model of speech.cpp for that test")
set(WHISPERCAPTION_TEST_SPEECH_WAV "" CACHE FILEPATH "16 kHz mono 16-bit WAV for that test")
set(WHISPERCAPTION_TEST_SPEECH_EXPECT "" CACHE STRING "A word the transcript of that WAV must contain")

if(NOT EXISTS "${WHISPER_CPP_DIR}/CMakeLists.txt")
    message(FATAL_ERROR "whisper.cpp not found in ${WHISPER_CPP_DIR}. "
        "Run 'git submodule update --init' or set -DWHISPER_CPP_DIR=...")
endif()

# whisper.cpp is built as DLLs that the plugin delay-loads from its own
# folder, so TVTest does not need them next to TVTest.exe.
# GPU backends are selected with the usual options, e.g. -DGGML_CUDA=ON or
# -DGGML_VULKAN=ON.
set(BUILD_SHARED_LIBS ON CACHE BOOL "" FORCE)
# The backends are DLLs that the plugin loads at run time: without the CUDA
# runtime (or the Vulkan driver) the GPU backend is skipped and the CPU is
# used. The CPU backend is built for several instruction sets, and the best
# one for the PC is picked.
set(GGML_BACKEND_DL ON CACHE BOOL "" FORCE)
set(GGML_NATIVE OFF CACHE BOOL "" FORCE)
set(GGML_CPU_ALL_VARIANTS ON CACHE BOOL "" FORCE)
set(WHISPER_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(WHISPER_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(WHISPER_BUILD_SERVER OFF CACHE BOOL "" FORCE)
add_subdirectory("${WHISPER_CPP_DIR}" whisper.cpp EXCLUDE_FROM_ALL)

# The plugin itself
add_library(WhisperCaption SHARED
    src/WhisperCaption.cpp
    src/WhisperCaption.rc
    src/CaptionTiming.h
    src/Engine.h
    src/Translator.cpp
    src/Recognizer.cpp
    src/Recognizer.h
    src/WhisperEngine.cpp
    src/Settings.cpp
    src/Settings.h
    src/SpeechCheck.h
    src/Text.h
    src/resource.h
)
set_target_properties(WhisperCaption PROPERTIES
    PREFIX ""
    SUFFIX ".tvtp"
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    # Static CRT: the plugin does not depend on the VC++ runtime being installed.
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
)
target_include_directories(WhisperCaption PRIVATE sdk)
target_compile_definitions(WhisperCaption PRIVATE UNICODE _UNICODE)
target_compile_options(WhisperCaption PRIVATE /utf-8 /W4)
target_link_libraries(WhisperCaption PRIVATE whisper ggml delayimp windowsapp)
target_link_options(WhisperCaption PRIVATE /DELAYLOAD:whisper.dll /DELAYLOAD:ggml.dll)

# speech.cpp has its own ggml, a fork, in DLLs named as whisper.cpp's. They go
# in Plugins/WhisperCaption/speech, and a process loads one engine or the other.
if(SPEECH_CPP_DIR)
    foreach(file speech.h speech.lib speech.dll ggml.dll ggml-base.dll)
        if(NOT EXISTS "${SPEECH_CPP_DIR}/${file}")
            message(FATAL_ERROR "${file} not found in SPEECH_CPP_DIR (${SPEECH_CPP_DIR})")
        endif()
    endforeach()
    target_sources(WhisperCaption PRIVATE src/SpeechEngine.cpp)
    target_include_directories(WhisperCaption PRIVATE "${SPEECH_CPP_DIR}")
    target_compile_definitions(WhisperCaption PRIVATE WHISPERCAPTION_SPEECH SPEECH_SHARED)
    target_link_libraries(WhisperCaption PRIVATE "${SPEECH_CPP_DIR}/speech.lib")
    target_link_options(WhisperCaption PRIVATE /DELAYLOAD:speech.dll)
    file(GLOB speech_dlls "${SPEECH_CPP_DIR}/*.dll")
    add_custom_command(TARGET WhisperCaption POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_BINARY_DIR}/Plugins/WhisperCaption/speech"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${speech_dlls} "${CMAKE_BINARY_DIR}/Plugins/WhisperCaption/speech/"
        COMMENT "Collecting the speech.cpp DLLs"
        VERBATIM
    )
endif()

# Lay out build/Plugins exactly as TVTest's Plugins folder expects:
#   Plugins/WhisperCaption.tvtp
#   Plugins/WhisperCaption/whisper.dll, ggml*.dll
set(WHISPERCAPTION_PLUGINS_DIR "${CMAKE_BINARY_DIR}/Plugins")
set(runtime_dlls)
foreach(target whisper ggml ggml-base ${GGML_AVAILABLE_BACKENDS})
    if(TARGET ${target})
        list(APPEND runtime_dlls "$<TARGET_FILE:${target}>")
    endif()
endforeach()
if(NOT runtime_dlls)
    message(FATAL_ERROR "No whisper.cpp runtime DLL targets were found to copy")
endif()
add_custom_command(TARGET WhisperCaption POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "${WHISPERCAPTION_PLUGINS_DIR}/WhisperCaption"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:WhisperCaption>" "${WHISPERCAPTION_PLUGINS_DIR}/"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${runtime_dlls} "${WHISPERCAPTION_PLUGINS_DIR}/WhisperCaption/"
    COMMENT "Collecting the plugin and whisper.cpp DLLs in ${WHISPERCAPTION_PLUGINS_DIR}"
    VERBATIM
)

# Integration test: a minimal TVTest host that feeds a WAV file through the
# plugin's audio callback and checks the transcript.
if(WHISPERCAPTION_BUILD_TESTS)
    add_executable(WhisperCaptionTestHost tests/Host.cpp)
    target_compile_features(WhisperCaptionTestHost PRIVATE cxx_std_20)
    target_include_directories(WhisperCaptionTestHost PRIVATE sdk src)
    target_compile_definitions(WhisperCaptionTestHost PRIVATE UNICODE _UNICODE)
    target_compile_options(WhisperCaptionTestHost PRIVATE /utf-8)
    target_link_libraries(WhisperCaptionTestHost PRIVATE user32)
    add_dependencies(WhisperCaptionTestHost WhisperCaption)

    enable_testing()
    # Checks SpeechCheck.h without the plugin.
    add_executable(SpeechCheckTest tests/SpeechCheck.cpp)
    target_compile_features(SpeechCheckTest PRIVATE cxx_std_20)
    target_compile_options(SpeechCheckTest PRIVATE /utf-8 /W4)
    add_test(NAME speech_check COMMAND SpeechCheckTest)

    # Needs neither a model nor a GPU, so it always runs.
    add_test(NAME creates_default_ini
        COMMAND ${CMAKE_COMMAND}
            -DHOST=$<TARGET_FILE:WhisperCaptionTestHost>
            -DPLUGINS_DIR=${WHISPERCAPTION_PLUGINS_DIR}
            -DWORK_DIR=${CMAKE_BINARY_DIR}/test-ini
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/ini.cmake
    )

    # Drives the settings dialog and checks what it saves. No model needed.
    add_test(NAME settings_dialog
        COMMAND ${CMAKE_COMMAND}
            -DHOST=$<TARGET_FILE:WhisperCaptionTestHost>
            -DPLUGINS_DIR=${WHISPERCAPTION_PLUGINS_DIR}
            -DWORK_DIR=${CMAKE_BINARY_DIR}/test-settings
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/settings.cmake
    )

    if(WHISPERCAPTION_TEST_MODEL)
        # transcribe_jfk uses the GPU in a GPU build. transcribe_jfk_cpu checks
        # that the CPU is used: the CUDA build hides the CUDA runtime, as on a
        # PC without it. The Vulkan driver comes with the graphics driver and
        # cannot be hidden, so the Vulkan build turns the GPU off (Gpu=0).
        set(devices "")
        set(gpu_build OFF)
        if(GGML_CUDA OR GGML_VULKAN)
            set(gpu_build ON)
        endif()
        if(gpu_build)
            set(devices gpu cpu)
        endif()
        if(NOT devices)
            set(devices cpu)
        endif()
        foreach(device ${devices})
            set(name transcribe_jfk)
            set(gpu 1)
            if(gpu_build AND device STREQUAL "cpu")
                set(name transcribe_jfk_cpu)
                if(NOT GGML_CUDA)
                    set(gpu 0)
                endif()
            endif()
            add_test(NAME ${name}
                COMMAND ${CMAKE_COMMAND}
                    -DHOST=$<TARGET_FILE:WhisperCaptionTestHost>
                    -DPLUGINS_DIR=${WHISPERCAPTION_PLUGINS_DIR}
                    -DWORK_DIR=${CMAKE_BINARY_DIR}/test-${device}
                    -DMODEL=${WHISPERCAPTION_TEST_MODEL}
                    -DWAV=${WHISPER_CPP_DIR}/samples/jfk.wav
                    -DEXPECT=country
                    -DLANGUAGE=en
                    -DDEVICE=${device}
                    -DGPU=${gpu}
                    -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/run.cmake
            )
            # The CPU is much slower with the large models.
            set_tests_properties(${name} PROPERTIES TIMEOUT 1200)
        endforeach()
    endif()

    # The Parakeet engine, with its own model, VAD model and Japanese speech.
    if(SPEECH_CPP_DIR AND WHISPERCAPTION_TEST_SPEECH_MODEL)
        foreach(var WHISPERCAPTION_TEST_SPEECH_VAD WHISPERCAPTION_TEST_SPEECH_WAV WHISPERCAPTION_TEST_SPEECH_EXPECT)
            if(NOT ${var})
                message(FATAL_ERROR "WHISPERCAPTION_TEST_SPEECH_MODEL needs ${var}")
            endif()
        endforeach()
        add_test(NAME transcribe_speech
            COMMAND ${CMAKE_COMMAND}
                -DHOST=$<TARGET_FILE:WhisperCaptionTestHost>
                -DPLUGINS_DIR=${WHISPERCAPTION_PLUGINS_DIR}
                -DWORK_DIR=${CMAKE_BINARY_DIR}/test-speech
                -DMODEL=${WHISPERCAPTION_TEST_SPEECH_MODEL}
                -DVAD_MODEL=${WHISPERCAPTION_TEST_SPEECH_VAD}
                -DWAV=${WHISPERCAPTION_TEST_SPEECH_WAV}
                -DEXPECT=${WHISPERCAPTION_TEST_SPEECH_EXPECT}
                -DLANGUAGE=ja
                -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/run.cmake
        )
        set_tests_properties(transcribe_speech PROPERTIES TIMEOUT 600)
    endif()
endif()
