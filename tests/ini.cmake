# Checks that loading the plugin creates WhisperCaption.ini with the defaults
# when there is none, and that it never overwrites an existing file.
# Called by ctest; see CMakeLists.txt for the arguments.

foreach(var HOST PLUGINS_DIR WORK_DIR)
    if(NOT DEFINED ${var})
        message(FATAL_ERROR "${var} is not set")
    endif()
endforeach()

function(run_host)
    execute_process(COMMAND "${HOST}" --init-only
        WORKING_DIRECTORY "${WORK_DIR}" RESULT_VARIABLE result)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "Host failed (${result})")
    endif()
endfunction()

set(ini "${WORK_DIR}/WhisperCaption.ini")
file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")
file(COPY "${PLUGINS_DIR}/WhisperCaption.tvtp" DESTINATION "${WORK_DIR}")

# 1. No ini: the plugin writes one with the defaults, UTF-16 with a BOM.
run_host()
if(NOT EXISTS "${ini}")
    message(FATAL_ERROR "WhisperCaption.ini was not created")
endif()
file(READ "${ini}" head LIMIT 2 HEX)
if(NOT head STREQUAL "fffe")
    message(FATAL_ERROR "WhisperCaption.ini has no UTF-16LE BOM (${head})")
endif()
file(STRINGS "${ini}" lines ENCODING UTF-16LE)
foreach(expected "[Settings]" "Model=ggml-large-v3-turbo-q5_0.bin" "Language=ja" "Gpu=1"
        "StepMs=1500" "LengthMs=10000" "SilenceLevel=100" "Overlay=1" "TranslationFormat=generic" "MinimumCaptionMs=1800"
        "TranslationServerArgs=-c 2048 -np 1 -ngl 99 --jinja")
    list(FIND lines "${expected}" index)
    if(index EQUAL -1)
        message(FATAL_ERROR "WhisperCaption.ini lacks '${expected}'")
    endif()
endforeach()

# 2. An existing ini is left exactly as it is.
file(WRITE "${ini}" "[Settings]\r\nLanguage=en\r\n")
file(SHA256 "${ini}" before)
run_host()
file(SHA256 "${ini}" after)
if(NOT before STREQUAL after)
    message(FATAL_ERROR "An existing WhisperCaption.ini was modified")
endif()
