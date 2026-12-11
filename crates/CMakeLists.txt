find_package(Corrosion REQUIRED)

corrosion_import_crate(MANIFEST_PATH ${CMAKE_CURRENT_SOURCE_DIR}/Cargo.toml)

# The generated C++ lands in the build tree, so put a .clang-tidy next to it to
# keep clang-tidy from analyzing code we don't own.
configure_file(
    generated.clang-tidy
    "${CMAKE_CURRENT_BINARY_DIR}/.clang-tidy"
    COPYONLY
)

add_custom_target(xrpl_crates)
add_dependencies(tidy_prerequisites xrpl_crates)

# On macOS, ld warns `ignoring duplicate libraries` when linking a crate.
# Corrosion is the source of both duplicates it names:
#
# * The crate archive and its cxxbridge archive, because
#   `corrosion_add_cxxbridge` makes the two depend on each other, and CMake
#   repeats a static library cycle on the link line so single-pass linkers can
#   resolve it. (LINK_INTERFACE_MULTIPLICITY can only raise that count.)
# * `-lSystem`, which Corrosion copies from rustc's `native-static-libs` even
#   though the compiler driver always links libSystem.
#
# ld needs neither: it resolves the cycle from one copy of each archive and
# links libSystem once. So silence the warning rather than rewrite Corrosion's
# link interface, which the cycle is also part of. The option itself is old —
# Xcode 15 is only where the warning became the default — and the check below
# leaves it out on a linker that does not know it.
if(is_macos)
    include(CheckLinkerFlag)
    check_linker_flag(
        CXX
        -Wl,-no_warn_duplicate_libraries
        have_no_warn_duplicate_libraries
    )
endif()

function(_unlink_libgcc_s crate)
    if(NOT (is_linux AND static))
        return()
    endif()

    # Corrosion exposes a crate's staticlib as an imported `<crate>-static`
    # target and puts the native libs in its INTERFACE_LINK_LIBRARIES. If either
    # of those changes, warn instead of silently letting libgcc_s.so.1 return.
    set(imported "${crate}-static")
    if(NOT TARGET ${imported})
        message(
            FATAL_ERROR
            "Corrosion did not create the imported target '${imported}', so "
            "libgcc_s cannot be removed from the link interface of '${crate}'. "
            "xrpld will link libgcc_s.so.1 dynamically. Check where Corrosion "
            "${CORROSION_VERSION} now records `native-static-libs`."
        )
        return()
    endif()

    get_target_property(libs ${imported} INTERFACE_LINK_LIBRARIES)
    if(NOT "gcc_s" IN_LIST libs)
        message(
            WARNING
            "'gcc_s' was not in the link interface of '${imported}' as "
            "expected. If the Rust toolchain stopped reporting it this "
            "workaround is obsolete and can be deleted; otherwise xrpld may "
            "link libgcc_s.so.1 dynamically. Verify with: "
            "objdump -p xrpld | grep NEEDED"
        )
        return()
    endif()

    list(REMOVE_ITEM libs gcc_s)
    set_property(TARGET ${imported} PROPERTY INTERFACE_LINK_LIBRARIES ${libs})
endfunction()

# rs_xrpl is the one static library of the crates that carry no staticlib of
# their own. Each of those is an rlib that rs_xrpl links: two Rust static
# libraries in one binary each carry the Rust standard library and the cxx
# runtime, and the linker refuses the duplicate symbols. The wasm crates are
# the exception — they build their own staticlib, which Corrosion imports, and
# add_xrpl_crate below wires each kind up its own way.
#
# `cc` picks its runtime flag from `crt-static` alone, so it compiles a crate's
# C++ with `-MT`; Debug needs `-MTd` (to match cmake/XrplCompiler.cmake).
if(is_msvc)
    corrosion_set_env_vars(rs_xrpl "$<$<CONFIG:Debug>:CXXFLAGS=-MTd>")
endif()
_unlink_libgcc_s(rs_xrpl)

function(add_xrpl_crate name)
    cmake_parse_arguments(ARG "" "CRATE" "FILES" ${ARGN})
    if(TARGET ${ARG_CRATE})
        # Corrosion imported the crate, so it builds a static library of its
        # own and already carries the directory corrosion_add_cxxbridge reads.
        _unlink_libgcc_s(${ARG_CRATE})
        if(is_msvc)
            corrosion_set_env_vars(
                ${ARG_CRATE}
                "$<$<CONFIG:Debug>:CXXFLAGS=-MTd>"
            )
        endif()
    else()
        # corrosion_add_cxxbridge reads the crate's directory from the target
        # named by CRATE, and Corrosion makes no target for an rlib. Crate
        # rs_<dir> is in crates/<dir>.
        string(REGEX REPLACE "^rs_" "" directory ${ARG_CRATE})
        add_library(${ARG_CRATE} INTERFACE)
        set_target_properties(
            ${ARG_CRATE}
            PROPERTIES
                INTERFACE_COR_PACKAGE_MANIFEST_PATH
                    "${CMAKE_CURRENT_SOURCE_DIR}/${directory}/Cargo.toml"
        )
    endif()
    corrosion_add_cxxbridge(
        ${name}_cxxbridge
        CRATE ${ARG_CRATE}
        FILES ${ARG_FILES}
    )
    if(NOT TARGET ${ARG_CRATE}-static)
        # The rlib's Rust symbols come from rs_xrpl, which links it. This is the
        # same link cycle that corrosion_add_cxxbridge makes for an imported crate.
        target_link_libraries(${name}_cxxbridge PRIVATE rs_xrpl-static)
        target_link_libraries(rs_xrpl-static INTERFACE ${name}_cxxbridge)
    endif()
    # Generated cxxbridge headers don't exist at configure time; CMake 3.28+
    # validates INTERFACE_SOURCES on consuming targets. Clear it to skip the
    # existence check — build-time ordering is enforced by the custom commands.
    set_target_properties(${name}_cxxbridge PROPERTIES INTERFACE_SOURCES "")
    if(have_no_warn_duplicate_libraries)
        target_link_options(
            ${name}_cxxbridge
            INTERFACE -Wl,-no_warn_duplicate_libraries
        )
    endif()
    add_dependencies(xrpl_crates ${name}_cxxbridge)
endfunction()

add_xrpl_crate(rs_hello_world CRATE rs_hello_world FILES lib.rs)
add_xrpl_crate(rs_shrincs CRATE rs_shrincs FILES lib.rs)

add_xrpl_crate(xrpl_wasm_vm_ffi CRATE xrpl_wasm_vm_ffi FILES lib.rs)

# The ffi crate's `build.rs` writes the ABI's enums and constants header here.
# Linking the crate already orders every consumer after the cargo build.
set(host_functions_bindgen_out_dir
    "${CMAKE_CURRENT_BINARY_DIR}/cbindgen/include"
)
# The cxxbridge target's include dirs reach the imported crate target, which CMake
# requires to exist at generate time.
file(MAKE_DIRECTORY ${host_functions_bindgen_out_dir})
corrosion_set_env_vars(
    xrpl_wasm_vm_ffi
    "HOST_FUNCTIONS_BINDGEN_OUT_DIR=${host_functions_bindgen_out_dir}"
)
target_include_directories(
    xrpl_wasm_vm_ffi_cxxbridge
    PUBLIC ${host_functions_bindgen_out_dir}
)

add_xrpl_crate(xrpl_wasm_testkit CRATE xrpl_wasm_testkit FILES lib.rs)

target_include_directories(
    xrpl_wasm_vm_ffi_cxxbridge
    PRIVATE ${CMAKE_SOURCE_DIR}/include
)
