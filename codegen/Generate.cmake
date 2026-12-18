#[===================================================================[
   Run by the 'code_gen' target, with python, macro_dir, scripts_dir,
   header_dir and test_dir defined.
#]===================================================================]

foreach(kind transactions ledger_entries)
    if(kind STREQUAL "transactions")
        set(script "${scripts_dir}/generate_tx_classes.py")
    else()
        set(script "${scripts_dir}/generate_ledger_classes.py")
    endif()
    file(MAKE_DIRECTORY "${header_dir}/${kind}" "${test_dir}/${kind}")
    execute_process(
        COMMAND
            "${python}" "${script}" "${macro_dir}/${kind}.macro" --header-dir
            "${header_dir}/${kind}" --test-dir "${test_dir}/${kind}"
            --sfields-macro "${macro_dir}/sfields.macro"
        RESULT_VARIABLE result
        OUTPUT_VARIABLE output
        ERROR_VARIABLE error
    )
    if(NOT result EQUAL 0)
        message(
            FATAL_ERROR
            "Code generation for ${kind} failed (${result}):\n${output}\n${error}"
        )
    endif()
endforeach()

message(STATUS "Protocol autogen: code generation complete")
