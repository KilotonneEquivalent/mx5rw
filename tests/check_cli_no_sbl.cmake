execute_process(
    COMMAND "${CLI}" write --help
    RESULT_VARIABLE help_result
    OUTPUT_VARIABLE help_output
    ERROR_VARIABLE help_error
)
set(help_text "${help_output}${help_error}")
if(help_text MATCHES "--sbl")
    message(FATAL_ERROR "write help still advertises the removed --sbl override")
endif()
if(NOT help_text MATCHES "Uses the embedded NC SBL")
    message(FATAL_ERROR "write help does not state that the SBL is embedded")
endif()

execute_process(
    COMMAND "${CLI}" --help
    OUTPUT_VARIABLE top_output
    ERROR_VARIABLE top_error
)
if("${top_output}${top_error}" MATCHES "--sbl")
    message(FATAL_ERROR "top-level help still advertises the removed --sbl override")
endif()

execute_process(
    COMMAND "${CLI}" set-key --help
    OUTPUT_VARIABLE key_output
    ERROR_VARIABLE key_error
)
if("${key_output}${key_error}" MATCHES "--sbl")
    message(FATAL_ERROR "key-command help still advertises the removed --sbl override")
endif()

# A legacy command must be rejected by argument parsing, before image loading,
# adapter discovery, or any possible ECU traffic.
execute_process(
    COMMAND "${CLI}" write --sbl obsolete.bin
    RESULT_VARIABLE old_result
    OUTPUT_VARIABLE old_output
    ERROR_VARIABLE old_error
)
set(old_text "${old_output}${old_error}")
if(old_result EQUAL 0)
    message(FATAL_ERROR "the removed --sbl override was still accepted")
endif()
if(NOT old_text MATCHES "unknown argument '--sbl'")
    message(FATAL_ERROR "legacy --sbl command was not rejected during argument parsing")
endif()

execute_process(
    COMMAND "${CLI}" write --image __mx5rw_cli_test_missing__.bin
    OUTPUT_VARIABLE missing_output
    ERROR_VARIABLE missing_error
)
if(NOT "${missing_output}${missing_error}" MATCHES "cannot open __mx5rw_cli_test_missing__.bin")
    message(FATAL_ERROR "write still appears to require a separate loader argument")
endif()

# --probe/--erase are gone: the CLI has one destructive write mode (full or
# --diff), and it must reject the old flags at argument parsing rather than
# silently ignoring them.
execute_process(
    COMMAND "${CLI}" write --image __mx5rw_cli_test_missing__.bin --probe --write
    RESULT_VARIABLE probe_result
    OUTPUT_VARIABLE probe_output
    ERROR_VARIABLE probe_error
)
set(probe_text "${probe_output}${probe_error}")
if(probe_result EQUAL 0)
    message(FATAL_ERROR "the removed --probe mode was still accepted")
endif()
if(NOT probe_text MATCHES "unknown argument '--probe'")
    message(FATAL_ERROR "removed --probe flag was not rejected during argument parsing: ${probe_text}")
endif()

execute_process(
    COMMAND "${CLI}" write --image __mx5rw_cli_test_missing__.bin --erase --write
    RESULT_VARIABLE erase_result
    OUTPUT_VARIABLE erase_output
    ERROR_VARIABLE erase_error
)
set(erase_text "${erase_output}${erase_error}")
if(erase_result EQUAL 0)
    message(FATAL_ERROR "the removed --erase mode was still accepted")
endif()
if(NOT erase_text MATCHES "unknown argument '--erase'")
    message(FATAL_ERROR "removed --erase flag was not rejected during argument parsing: ${erase_text}")
endif()
