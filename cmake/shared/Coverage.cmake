# cspell:words fprofile gcovr noncode
#[===================================================================[
   Code coverage with GCC or Clang, reported by gcovr.

   Include it once the 'coverage' option is defined.
   When the option is OFF, the functions do nothing,
   so they can be called unconditionally.

   target_enable_coverage(<target> <PRIVATE|PUBLIC|INTERFACE>)
     Compile and link the target, or its consumers, with coverage instrumentation.

   add_coverage_report(<name>
                       [FORMAT html-details|html|xml|json|lcov|txt]
                       [EXCLUDE <path>...]
                       [DEPENDS <target>...]
                       [EXTRA_ARGS <arg>...])
     Add a target writing a report of the coverage data
     that running the instrumented binaries collected;
     each run adds to it.
     The report goes to <name>/index.html for html-details (the default),
     and to <name>.<format> otherwise.
     EXCLUDE paths are relative to PROJECT_SOURCE_DIR,
     and DEPENDS targets that do not exist are ignored.
#]===================================================================]

include_guard(GLOBAL)
include(CompilationEnv)

if(NOT coverage)
    function(target_enable_coverage)
    endfunction()
    function(add_coverage_report)
    endfunction()
    return()
endif()

if(is_msvc)
    message(FATAL_ERROR "coverage=ON is not supported with MSVC")
endif()

set(coverage_compile_options --coverage -fprofile-update=atomic)
if(is_gcc)
    list(APPEND coverage_compile_options -fprofile-abs-path)
endif()

find_program(GCOVR_PATH gcovr REQUIRED)
if(is_gcc)
    string(REGEX MATCH "^[0-9]+" gcc_major "${CMAKE_CXX_COMPILER_VERSION}")
    find_program(GCOV_PATH NAMES gcov-${gcc_major} gcov REQUIRED)
    set(coverage_gcov_tool "${GCOV_PATH}")
elseif(is_apple_clang)
    execute_process(
        COMMAND xcrun -f llvm-cov
        OUTPUT_VARIABLE llvm_cov
        OUTPUT_STRIP_TRAILING_WHITESPACE
        COMMAND_ERROR_IS_FATAL ANY
    )
    set(coverage_gcov_tool "${llvm_cov} gcov")
else()
    find_program(LLVM_COV_PATH llvm-cov REQUIRED)
    set(coverage_gcov_tool "${LLVM_COV_PATH} gcov")
endif()

cmake_host_system_information(
    RESULT coverage_jobs
    QUERY NUMBER_OF_LOGICAL_CORES
)

function(target_enable_coverage target scope)
    target_compile_options(${target} ${scope} ${coverage_compile_options})
    target_link_options(${target} ${scope} --coverage)
endfunction()

function(add_coverage_report name)
    cmake_parse_arguments(arg "" "FORMAT" "EXCLUDE;DEPENDS;EXTRA_ARGS" ${ARGN})
    if(NOT arg_FORMAT)
        set(arg_FORMAT html-details)
    endif()

    set(report "${PROJECT_BINARY_DIR}/${name}.${arg_FORMAT}")
    if(arg_FORMAT STREQUAL "html-details")
        set(report "${PROJECT_BINARY_DIR}/${name}/index.html")
        set(format_args --html-details)
    elseif(arg_FORMAT STREQUAL "html")
        set(format_args --html-self-contained --html)
    elseif(arg_FORMAT STREQUAL "xml")
        set(format_args --cobertura-pretty --cobertura)
    elseif(arg_FORMAT STREQUAL "json")
        set(format_args --json-pretty --json)
    elseif(arg_FORMAT MATCHES "^(lcov|txt)$")
        set(format_args --${arg_FORMAT})
    else()
        message(
            FATAL_ERROR
            "Unsupported coverage format '${arg_FORMAT}', use one of: html-details html xml json lcov txt"
        )
    endif()

    set(exclude_args)
    foreach(path IN LISTS arg_EXCLUDE)
        cmake_path(ABSOLUTE_PATH path BASE_DIRECTORY "${PROJECT_SOURCE_DIR}")
        list(APPEND exclude_args "--exclude=${path}")
    endforeach()

    set(depends)
    foreach(target IN LISTS arg_DEPENDS)
        if(TARGET ${target})
            list(APPEND depends ${target})
        endif()
    endforeach()

    cmake_path(GET report PARENT_PATH report_dir)
    add_custom_target(
        ${name}
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${report_dir}"
        COMMAND
            "${GCOVR_PATH}" --gcov-executable "${coverage_gcov_tool}"
            --gcov-ignore-parse-errors=negative_hits.warn_once_per_file --root
            "${PROJECT_SOURCE_DIR}" --object-directory "${PROJECT_BINARY_DIR}"
            --exclude-throw-branches --exclude-noncode-lines
            --exclude-unreachable-branches --print-summary -j ${coverage_jobs}
            ${exclude_args} ${format_args} "${report}" ${arg_EXTRA_ARGS}
        DEPENDS ${depends}
        BYPRODUCTS "${report}"
        WORKING_DIRECTORY "${PROJECT_BINARY_DIR}"
        COMMENT "Writing the coverage report to ${report}"
        VERBATIM
    )
endfunction()
