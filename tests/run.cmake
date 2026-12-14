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

if(NOT DEFINED GPU)
    set(GPU 1)
endif()
file(TO_NATIVE_PATH "${MODEL}" model_native)
file(WRITE "${WORK_DIR}/WhisperCaption.ini"
    "[Settings]\r\nModel=${model_native}\r\nLanguage=${LANGUAGE}\r\nGpu=${GPU}\r\n")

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
