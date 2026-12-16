# cspell:words ucodegen
#[===================================================================[
   Protocol code generation: the 'setup_code_gen' and 'code_gen' targets.

   The top-level build adds this directory with add_subdirectory.
   It also works as a standalone project,
   which needs neither the dependencies nor a compiler,
   since the generation is pure Python:

     cmake -S codegen -B build/codegen
     cmake --build build/codegen --target setup_code_gen
     cmake --build build/codegen --target code_gen
#]===================================================================]

cmake_minimum_required(VERSION 3.16)

project(xrpl_codegen LANGUAGES NONE)

get_filename_component(xrpl_root "${CMAKE_CURRENT_SOURCE_DIR}" DIRECTORY)

set(CODEGEN_VENV_DIR
    "${xrpl_root}/.venv"
    CACHE PATH
    "Python virtual environment for code generation, created by setup_code_gen. Empty to install the dependencies globally."
)

set(macro_dir "${xrpl_root}/include/xrpl/protocol/detail")
set(scripts_dir "${CMAKE_CURRENT_SOURCE_DIR}")
set(autogen_header_dir "${xrpl_root}/include/xrpl/protocol_autogen")
set(autogen_test_dir "${xrpl_root}/src/tests/libxrpl/protocol_autogen")
set(requirements_file "${scripts_dir}/requirements.txt")

find_package(Python3 COMPONENTS Interpreter)
if(NOT Python3_Interpreter_FOUND)
    message(
        WARNING
        "Python3 not found. The 'code_gen' and 'setup_code_gen' targets will not be available."
    )
    return()
endif()

# Warn if pip is configured with a non-default index (may need VPN).
execute_process(
    COMMAND "${Python3_EXECUTABLE}" -m pip config get global.index-url
    OUTPUT_VARIABLE pip_index_url
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET
    RESULT_VARIABLE pip_config_result
)
if(
    pip_config_result EQUAL 0
    AND pip_index_url
    AND NOT pip_index_url MATCHES "^https://pypi\\.(python\\.)?org/simple/?$"
)
    message(
        WARNING
        "Private pip index URL detected: ${pip_index_url}\n"
        "You may need to connect to VPN to access this URL."
    )
endif()

if(CODEGEN_VENV_DIR)
    if(CMAKE_HOST_WIN32)
        set(codegen_python "${CODEGEN_VENV_DIR}/Scripts/python.exe")
    else()
        set(codegen_python "${CODEGEN_VENV_DIR}/bin/python")
    endif()
    set(create_venv
        COMMAND
        "${Python3_EXECUTABLE}"
        -m
        venv
        "${CODEGEN_VENV_DIR}"
    )
else()
    set(codegen_python "${Python3_EXECUTABLE}")
    set(create_venv)
    message(
        WARNING
        "CODEGEN_VENV_DIR is not set. Dependencies will be installed globally.\n"
        "If this is not intended, reconfigure with:\n"
        "  cmake . -UCODEGEN_VENV_DIR"
    )
endif()

add_custom_target(
    setup_code_gen
    ${create_venv}
    COMMAND "${codegen_python}" -m pip install -r "${requirements_file}"
    WORKING_DIRECTORY "${xrpl_root}"
    COMMENT "Installing code generation dependencies..."
    VERBATIM
)

file(
    GLOB_RECURSE codegen_inputs
    CONFIGURE_DEPENDS
    "${scripts_dir}/*.py"
    "${scripts_dir}/*.mako"
)
list(
    APPEND codegen_inputs
    "${macro_dir}/transactions.macro"
    "${macro_dir}/ledger_entries.macro"
    "${macro_dir}/sfields.macro"
    "${requirements_file}"
)
add_custom_target(
    code_gen
    COMMAND
        "${CMAKE_COMMAND}" "-Dpython=${codegen_python}"
        "-Dmacro_dir=${macro_dir}" "-Dscripts_dir=${scripts_dir}"
        "-Dheader_dir=${autogen_header_dir}" "-Dtest_dir=${autogen_test_dir}" -P
        "${scripts_dir}/Generate.cmake"
    WORKING_DIRECTORY "${xrpl_root}"
    COMMENT "Running protocol code generation..."
    SOURCES ${codegen_inputs}
    VERBATIM
)
