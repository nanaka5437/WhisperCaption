# Runs the settings dialog test in a scratch Plugins folder with dummy
# models, so that the dialog has something to list.
# Called by ctest; see CMakeLists.txt for the arguments.

foreach(var HOST PLUGINS_DIR WORK_DIR)
    if(NOT DEFINED ${var})
        message(FATAL_ERROR "${var} is not set")
    endif()
endforeach()

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}/WhisperCaption")
file(COPY "${PLUGINS_DIR}/WhisperCaption.tvtp" DESTINATION "${WORK_DIR}")
file(WRITE "${WORK_DIR}/WhisperCaption/a.bin" "")
file(WRITE "${WORK_DIR}/WhisperCaption/b.bin" "")
# Listed: Parakeet's model. Not listed: the VAD model and a translation model.
file(WRITE "${WORK_DIR}/WhisperCaption/parakeet-test.gguf" "")
file(WRITE "${WORK_DIR}/WhisperCaption/silero-vad-309K-v6.2-F32.gguf" "")
file(WRITE "${WORK_DIR}/WhisperCaption/translategemma-4b-it-Q4_K_M.gguf" "")

execute_process(COMMAND "${HOST}" --settings
    WORKING_DIRECTORY "${WORK_DIR}" RESULT_VARIABLE result)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "Settings dialog test failed (${result})")
endif()
