foreach(required CLI SAMPLE OUTPUT_DIR CRASH)
    if(NOT DEFINED ${required})
        message(FATAL_ERROR "Missing ${required}")
    endif()
endforeach()
string(RANDOM LENGTH 16 ALPHABET 0123456789abcdef suffix)
set(recording "${OUTPUT_DIR}/archive-${suffix}.titan")
execute_process(COMMAND "${CLI}" --input "${SAMPLE}" --archive "${recording}" --format json
    RESULT_VARIABLE create OUTPUT_VARIABLE direct ERROR_VARIABLE create_diagnostics)
execute_process(COMMAND "${CLI}" --archive-input "${recording}" --format json
    RESULT_VARIABLE read OUTPUT_VARIABLE replay ERROR_VARIABLE replay_diagnostics)
file(REMOVE "${recording}")
if(NOT create EQUAL 0 OR NOT read EQUAL 0 OR NOT direct STREQUAL replay OR
    NOT replay_diagnostics MATCHES "events=19 selected=19 malformed=0 clock=1")
    message(FATAL_ERROR "Archive round-trip failed: ${create_diagnostics} ${replay_diagnostics}")
endif()
string(JSON count LENGTH "${replay}")
if(NOT count EQUAL 19)
    message(FATAL_ERROR "Unexpected exported row count ${count}")
endif()

execute_process(COMMAND "${CRASH}" "${recording}" RESULT_VARIABLE crashed)
execute_process(COMMAND "${CLI}" --archive-input "${recording}"
    RESULT_VARIABLE resumed ERROR_VARIABLE partial)
file(REMOVE "${recording}")
if(NOT crashed EQUAL 61 OR NOT resumed EQUAL 0 OR NOT partial MATCHES "archive=partial" OR
    NOT partial MATCHES "^events=([1-9][0-9]+)")
    message(FATAL_ERROR "Could not read committed blocks after abrupt writer exit: ${partial}")
endif()
if(CMAKE_MATCH_1 GREATER_EQUAL 6000)
    message(FATAL_ERROR "Uncommitted archive block was unexpectedly visible")
endif()

