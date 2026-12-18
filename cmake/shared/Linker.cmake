#[===================================================================[
   Linker selection and linker warnings.
#]===================================================================]

include_guard(GLOBAL)
include(CompilationEnv)
include(CheckLinkerFlag)

# On Linux, the first available of mold and lld (Clang only),
# unless disabled or overridden with CMAKE_LINKER_TYPE.
# Not ld.bfd for GCC sanitizer builds: its TLS relaxation rewrites an add into a lea,
# which sets no flags, but GCC uses the flags of that add for UBSan's null checks.
option(use_mold "Use the mold linker if available (Linux only)" ON)
option(use_lld "Use the lld linker if available (Linux with Clang only)" ON)

if(is_linux AND NOT DEFINED CMAKE_LINKER_TYPE)
    set(candidates)
    if(use_mold)
        list(APPEND candidates mold)
    endif()
    if(use_lld AND is_any_clang)
        list(APPEND candidates lld)
    endif()
    foreach(linker IN LISTS candidates)
        check_linker_flag(CXX -fuse-ld=${linker} have_${linker})
        if(have_${linker})
            string(TOUPPER ${linker} CMAKE_LINKER_TYPE)
            break()
        endif()
    endforeach()
endif()
if(DEFINED CMAKE_LINKER_TYPE)
    message(STATUS "Linker: ${CMAKE_LINKER_TYPE}")
endif()

# Linker warnings are errors where we control the toolchain and the dependencies:
# CI and the Nix dev shell.
# On non-Nix macOS, the deployment target warning is suppressed,
# because an old Conan profile may not pin os.version.
# Only the new Apple linker understands that flag, so probe for it.
if(is_ci OR is_nix_compiler)
    if(is_macos)
        add_link_options(-Wl,-fatal_warnings)
    elseif(is_linux)
        add_link_options(-Wl,--fatal-warnings)
    endif()
elseif(is_macos)
    check_linker_flag(
        CXX
        -Wl,-deployment_target_mismatches,suppress
        have_deployment_target_mismatches
    )
    if(have_deployment_target_mismatches)
        add_link_options(-Wl,-deployment_target_mismatches,suppress)
    endif()
endif()
