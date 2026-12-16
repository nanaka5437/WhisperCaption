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
endif()
