# cspell:words bigobj Bstatic dndebug errorreport fprofile fstack latomic nologo nominmax rdynamic relro subobject wsuggest
#[===================================================================[
   Compiler settings.

   The project-wide settings below apply to every target created afterwards,
   third-party subprojects (validator-keys, the Rust crates) included.
   The settings meant only for xrpld's own code live in 'xrpl.options'.
#]===================================================================]

include_guard(GLOBAL)
include(CompilationEnv)
include(Options)
include(Coverage)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# Nothing imports C++ modules, so don't scan the sources for them.
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
# The Conan toolchain sets it from the fPIC option.
if(NOT DEFINED CMAKE_POSITION_INDEPENDENT_CODE)
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
endif()

add_compile_definitions(
    $<$<CONFIG:Debug>:DEBUG>
    $<$<CONFIG:Debug>:_DEBUG>
    # TODO: Remove once we have migrated functions from OpenSSL 1.x to 3.x.
    OPENSSL_SUPPRESS_DEPRECATED
)

if(assert)
    foreach(var CMAKE_C_FLAGS_RELEASE CMAKE_CXX_FLAGS_RELEASE)
        string(REGEX REPLACE "[-/]DNDEBUG" "" ${var} "${${var}}")
    endforeach()
endif()

if(is_msvc)
    # Replaced by -EHa below.
    string(REGEX REPLACE "[-/]EH[a-z]+" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    # ccache cannot cache the /Zi program database, and CI needs no debug info.
    set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT
        "$<$<AND:$<NOT:$<BOOL:${is_ci}>>,$<CONFIG:Debug>>:Embedded>"
    )

    add_compile_options(
        -bigobj
        -fp:precise
        -Gd
        -Gm-
        -Gy-
        -MP
        -openmp-
        -errorReport:none
        -nologo
        # Unknown pragmas
        -wd4068
        # Signed/unsigned comparison
        -wd4018
        # Float to int possible loss of data
        -wd4244
        # size_t to T possible loss of data
        -wd4267
        # Int to bool performance
        -wd4800
        # Decorated name length exceeded
        -wd4503
        $<$<COMPILE_LANGUAGE:CXX>:-EHa>
        $<$<COMPILE_LANGUAGE:CXX>:-GR>
        $<$<CONFIG:Release>:-Ox>
        $<$<AND:$<COMPILE_LANGUAGE:CXX>,$<CONFIG:Debug>>:-GS>
        $<$<AND:$<COMPILE_LANGUAGE:CXX>,$<CONFIG:Debug>>:-Zc:forScope>
        $<$<BOOL:${werr}>:-WX>
    )
    add_compile_definitions(
        _WIN32_WINNT=0x6000
        _SCL_SECURE_NO_WARNINGS
        _CRT_SECURE_NO_WARNINGS
        WIN32_LEAN_AND_MEAN
        NOMINMAX
        # TODO: Resolve these warnings, don't just silence them
        _SILENCE_ALL_CXX17_DEPRECATION_WARNINGS
        $<$<AND:$<COMPILE_LANGUAGE:CXX>,$<CONFIG:Debug>>:_CRTDBG_MAP_ALLOC>
    )
    add_link_options(-errorreport:none -machine:X64 -ignore:4099)
else()
    # The -Wno-* options must follow the options that enable those warnings.
    add_compile_options(
        -Wall
        -Wdeprecated
        $<$<BOOL:${wextra}>:-Wextra>
        $<$<BOOL:${wextra}>:-Wno-unused-parameter>
        -Wno-sign-compare
        -Wno-unused-but-set-variable
        $<$<BOOL:${is_gcc}>:-Wno-unknown-pragmas>
        # A unity build includes sources into one file,
        # so GCC takes their anonymous namespaces for those of a header.
        $<$<BOOL:${is_gcc}>:-Wno-subobject-linkage>
        $<$<BOOL:${is_any_clang}>:-Wno-unknown-warning-option>
        $<$<BOOL:${is_any_clang}>:-Wno-deprecated-declarations>
        $<$<BOOL:${werr}>:-Werror>
        -fstack-protector
        $<$<NOT:$<CONFIG:Debug>>:-fno-strict-aliasing>
        $<$<AND:$<BOOL:${is_gcc}>,$<CONFIG:Debug>>:-O0>
        # Debug symbols in Release, for useful stack traces.
        $<$<CONFIG:Release>:-g>
    )

    # libc++ only annotates its mutexes for the analysis on request.
    if(thread_safety_analysis)
        add_compile_options(-Wthread-safety)
        add_compile_definitions(_LIBCPP_ENABLE_THREAD_SAFETY_ANNOTATIONS)
    endif()

    add_link_options(-rdynamic)
    if(is_linux)
        add_link_options(-Wl,-z,relro,-z,now,--build-id)
        # libgcc stays dynamic:
        # with -static-libgcc, an exception thrown from a std::call_once callable
        # hangs or crashes, depending on glibc.
        if(static)
            add_link_options(-static-libstdc++)
        endif()
        # libatomic is required for atomic operations on aarch64.
        if(is_arm64)
            add_link_options(
                -Wl,--push-state
                -Wl,-Bstatic
                -latomic
                -Wl,--pop-state
            )
        endif()
    endif()

    # Conan turns `compiler.libcxx` into `-stdlib=libstdc++` or `-stdlib=libc++` in CMAKE_CXX_FLAGS,
    # which CMake passes to both compiling and linking.
    # The Nixpkgs Clang wrapper supplies the include paths the flag would select,
    # so it is unused when compiling, which -Werror turns into an error.
    # Linking still needs it to select the C++ runtime, so keep it for linking only.
    string(
        REGEX MATCH "-stdlib=(libstdc\\+\\+|libc\\+\\+)"
        cxx_stdlib_flag
        "${CMAKE_CXX_FLAGS}"
    )
    if(is_nix_compiler AND is_linux AND is_any_clang AND cxx_stdlib_flag)
        string(
            REPLACE "${cxx_stdlib_flag}"
            ""
            CMAKE_CXX_FLAGS
            "${CMAKE_CXX_FLAGS}"
        )
        string(STRIP "${CMAKE_CXX_FLAGS}" CMAKE_CXX_FLAGS)
        add_link_options($<$<LINK_LANGUAGE:CXX>:${cxx_stdlib_flag}>)
    endif()
endif()

# Settings for xrpld's own code only.
add_library(xrpl.options INTERFACE)
target_compile_definitions(
    xrpl.options
    INTERFACE
        $<$<BOOL:${voidstar}>:ENABLE_VOIDSTAR>
        $<$<BOOL:${TRUNCATED_THREAD_NAME_LOGS}>:TRUNCATED_THREAD_NAME_LOGS>
        $<$<BOOL:${single_io_service_thread}>:XRPL_SINGLE_IO_SERVICE_THREAD=1>
        $<$<BOOL:${beast_no_unit_test_inline}>:BEAST_NO_UNIT_TEST_INLINE=1>
        # Profiles measure the code without asserts, unless they are requested.
        $<$<AND:$<BOOL:${profile}>,$<NOT:$<BOOL:${assert}>>>:NDEBUG>
)
target_compile_options(
    xrpl.options
    INTERFACE
        $<$<BOOL:${perf}>:-fno-omit-frame-pointer>
        $<$<BOOL:${profile}>:-pg>
)
target_link_options(xrpl.options INTERFACE $<$<BOOL:${profile}>:-pg>)
if(is_gcc)
    target_compile_options(
        xrpl.options
        INTERFACE
            $<$<COMPILE_LANGUAGE:CXX>:-Wsuggest-override>
            -Wno-maybe-uninitialized
    )
endif()

target_enable_coverage(xrpl.options INTERFACE)

# Define the SANITIZERS macro for BuildInfo.cpp,
# plus one XRPL_<NAME> macro per active sanitizer,
# so that code can test for a specific one with #ifdef
# instead of parsing the dot-joined SANITIZERS string.
set(sanitizers_list)
if(SANITIZERS MATCHES "address")
    list(APPEND sanitizers_list "ASAN")
endif()
if(SANITIZERS MATCHES "thread")
    list(APPEND sanitizers_list "TSAN")
endif()
if(SANITIZERS MATCHES "undefinedbehavior")
    list(APPEND sanitizers_list "UBSAN")
endif()
if(SANITIZERS MATCHES "memory")
    list(APPEND sanitizers_list "MSAN")
    # Off until the csf scheduler and the aged unordered containers are fixed.
    target_compile_options(
        xrpl.options
        INTERFACE -fno-sanitize-memory-use-after-dtor
    )
endif()
if(sanitizers_list)
    list(TRANSFORM sanitizers_list PREPEND "XRPL_" OUTPUT_VARIABLE defines)
    list(JOIN sanitizers_list "." sanitizers_str)
    target_compile_definitions(
        xrpl.options
        INTERFACE ${defines} SANITIZERS=${sanitizers_str}
    )
endif()
