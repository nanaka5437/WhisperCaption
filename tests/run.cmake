# Runs the integration test in a scratch folder laid out like TVTest's Plugins
# folder, so that the build output in Plugins/ is left untouched.
# Called by ctest; see CMakeLists.txt for the arguments.

foreach(var HOST PLUGINS_DIR WORK_DIR MODEL WAV EXPECT LANGUAGE)
    if(NOT DEFINED ${var})
        message(FATAL_ERROR "${var} is not set")
    endif()
endforeach()
if(NOT EXISTS "${MODEL}")
    message(FATAL_ERROR "Model not found: ${MODEL}")
endif()

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}/WhisperCaption")
file(COPY "${PLUGINS_DIR}/WhisperCaption.tvtp" DESTINATION "${WORK_DIR}")
file(GLOB dlls "${PLUGINS_DIR}/WhisperCaption/*.dll")
file(COPY ${dlls} DESTINATION "${WORK_DIR}/WhisperCaption")
if(IS_DIRECTORY "${PLUGINS_DIR}/WhisperCaption/speech")
    file(COPY "${PLUGINS_DIR}/WhisperCaption/speech" DESTINATION "${WORK_DIR}/WhisperCaption")
endif()

if(NOT DEFINED GPU)
    set(GPU 1)
endif()
file(TO_NATIVE_PATH "${MODEL}" model_native)
set(vad_line "")
if(DEFINED VAD_MODEL)
    # VAD_MODEL (optional): the Silero VAD model of the Parakeet engine.
    file(TO_NATIVE_PATH "${VAD_MODEL}" vad_native)
    set(vad_line "VadModel=${vad_native}\r\n")
endif()
set(ini_utf8 "${WORK_DIR}/WhisperCaption.ini.utf8")
file(WRITE "${ini_utf8}"
    "[Settings]\r\nModel=${model_native}\r\nLanguage=${LANGUAGE}\r\nGpu=${GPU}\r\n${vad_line}")
# Write WhisperCaption.ini as UTF-16LE with BOM so non-ASCII model paths survive GetPrivateProfileStringW.
# The paths go through the environment: powershell -Command does not fill $args.
execute_process(
    COMMAND ${CMAKE_COMMAND} -E env "INI_FROM=${ini_utf8}" "INI_TO=${WORK_DIR}/WhisperCaption.ini"
        powershell -NoProfile -NonInteractive -Command
        "$ErrorActionPreference = 'Stop'; [IO.File]::WriteAllText($env:INI_TO, [IO.File]::ReadAllText($env:INI_FROM), [Text.Encoding]::Unicode)"
    RESULT_VARIABLE ini_result
)
file(REMOVE "${ini_utf8}")
if(NOT ini_result EQUAL 0)
    message(FATAL_ERROR "Failed to write UTF-16LE WhisperCaption.ini (${ini_result})")
endif()

# DEVICE (optional): gpu or cpu, the device the status must show. cpu also
# hides the CUDA runtime from the plugin.
execute_process(
    COMMAND "${HOST}" "${WAV}" "${EXPECT}" ${DEVICE}
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE result
)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "Integration test failed (${result})")
endif()
