#[===================================================================[
   The libxrpl library and the xrpld executable.
#]===================================================================]

include_guard(GLOBAL)
include(Dependencies)
include(Modules)
include(PatchNixBinary)
include(Protobuf)
include(Settings)
include(VerifyHeaders)
include(Version)

# Level 01
xrpl_add_module(xrpl beast)
target_link_libraries(
    xrpl.libxrpl.beast
    PUBLIC xrpl.options xrpl.dependencies xrpl.libpb
)

xrpl_add_module(xrpl git)
target_compile_definitions(
    xrpl.libxrpl.git
    PRIVATE
        GIT_COMMIT_HASH="${GIT_COMMIT_HASH}"
        GIT_BUILD_BRANCH="${GIT_BUILD_BRANCH}"
)
target_link_libraries(
    xrpl.libxrpl.git
    PUBLIC xrpl.options xrpl.dependencies xrpl.libpb
)

# Level 02
xrpl_add_module(xrpl basics)
target_link_libraries(xrpl.libxrpl.basics PUBLIC xrpl.libxrpl.beast)

# Level 03
xrpl_add_module(xrpl config)
target_link_libraries(xrpl.libxrpl.config PUBLIC xrpl.libxrpl.basics)

xrpl_add_module(xrpl json)
target_link_libraries(xrpl.libxrpl.json PUBLIC xrpl.libxrpl.basics)

xrpl_add_module(xrpl crypto)
target_link_libraries(xrpl.libxrpl.crypto PUBLIC xrpl.libxrpl.basics)

# Level 04
xrpl_add_module(xrpl protocol)
target_link_libraries(
    xrpl.libxrpl.protocol
    PUBLIC xrpl.libxrpl.crypto xrpl.libxrpl.git xrpl.libxrpl.json
)
# Only on BuildInfo.cpp, so a new version does not rebuild the whole module.
set_source_files_properties(
    "${PROJECT_SOURCE_DIR}/src/libxrpl/protocol/BuildInfo.cpp"
    PROPERTIES COMPILE_DEFINITIONS XRPLD_VERSION="${XRPLD_VERSION}"
)

# Level 05
xrpl_add_module(xrpl protocol_autogen)
target_link_libraries(
    xrpl.libxrpl.protocol_autogen
    PUBLIC xrpl.libxrpl.protocol
)

# Level 06
xrpl_add_module(xrpl core)
target_link_libraries(
    xrpl.libxrpl.core
    PUBLIC
        xrpl.libxrpl.basics
        xrpl.libxrpl.config
        xrpl.libxrpl.json
        xrpl.libxrpl.protocol
        xrpl.libxrpl.protocol_autogen
)

# Level 07
xrpl_add_module(xrpl resource)
target_link_libraries(xrpl.libxrpl.resource PUBLIC xrpl.libxrpl.protocol)

xrpl_add_module(xrpl peerfinder)
target_link_libraries(
    xrpl.libxrpl.peerfinder
    PUBLIC xrpl.libxrpl.basics xrpl.libxrpl.protocol
)

# Level 08
xrpl_add_module(xrpl net)
target_link_libraries(
    xrpl.libxrpl.net
    PUBLIC
        xrpl.libxrpl.basics
        xrpl.libxrpl.json
        xrpl.libxrpl.protocol
        xrpl.libxrpl.resource
)

xrpl_add_module(xrpl nodestore)
target_link_libraries(
    xrpl.libxrpl.nodestore
    PUBLIC
        xrpl.libxrpl.basics
        xrpl.libxrpl.config
        xrpl.libxrpl.json
        xrpl.libxrpl.protocol
)

xrpl_add_module(xrpl shamap)
target_link_libraries(
    xrpl.libxrpl.shamap
    PUBLIC
        xrpl.libxrpl.basics
        xrpl.libxrpl.crypto
        xrpl.libxrpl.protocol
        xrpl.libxrpl.nodestore
)

xrpl_add_module(xrpl rdb)
target_link_libraries(
    xrpl.libxrpl.rdb
    PUBLIC xrpl.libxrpl.basics xrpl.libxrpl.config xrpl.libxrpl.core
)

xrpl_add_module(xrpl server)
target_link_libraries(
    xrpl.libxrpl.server
    PUBLIC
        xrpl.libxrpl.config
        xrpl.libxrpl.protocol
        xrpl.libxrpl.core
        xrpl.libxrpl.rdb
        xrpl.libxrpl.resource
)

xrpl_add_module(xrpl conditions)
target_link_libraries(xrpl.libxrpl.conditions PUBLIC xrpl.libxrpl.server)

xrpl_add_module(xrpl ledger)
target_link_libraries(
    xrpl.libxrpl.ledger
    PUBLIC
        xrpl.libxrpl.basics
        xrpl.libxrpl.json
        xrpl.libxrpl.protocol
        xrpl.libxrpl.protocol_autogen
        xrpl.libxrpl.rdb
        xrpl.libxrpl.server
        xrpl.libxrpl.shamap
        xrpl.libxrpl.conditions
)

xrpl_add_module(xrpl tx)
target_link_libraries(xrpl.libxrpl.tx PUBLIC xrpl.libxrpl.ledger)

xrpl_add_module(xrpl consensus)
target_link_libraries(
    xrpl.libxrpl.consensus
    PUBLIC
        xrpl.libxrpl.basics
        xrpl.libxrpl.json
        xrpl.libxrpl.protocol
        xrpl.libxrpl.ledger
)

# libxrpl is made of the modules alone:
# every directory in src/libxrpl must be one.
add_library(xrpl.libxrpl)
add_library(xrpl::libxrpl ALIAS xrpl.libxrpl)
set_target_properties(xrpl.libxrpl PROPERTIES OUTPUT_NAME xrpl)
file(
    GLOB module_dirs
    CONFIGURE_DEPENDS
    LIST_DIRECTORIES true
    RELATIVE "${PROJECT_SOURCE_DIR}/src/libxrpl"
    "${PROJECT_SOURCE_DIR}/src/libxrpl/*"
)
foreach(module IN LISTS module_dirs)
    if(NOT TARGET xrpl.libxrpl.${module})
        message(
            FATAL_ERROR
            "src/libxrpl/${module} is not a module, add it in ${CMAKE_CURRENT_LIST_FILE}"
        )
    endif()
    target_link_libraries(xrpl.libxrpl PUBLIC xrpl.libxrpl.${module})
endforeach()

if(NOT xrpld)
    return()
endif()

add_executable(xrpld)
patch_nix_binary(xrpld)
# A parent project builds xrpld only on request.
if(NOT PROJECT_IS_TOP_LEVEL)
    set_target_properties(
        xrpld
        PROPERTIES EXCLUDE_FROM_ALL ON EXCLUDE_FROM_DEFAULT_BUILD ON
    )
endif()
file(
    GLOB_RECURSE sources
    CONFIGURE_DEPENDS
    "${PROJECT_SOURCE_DIR}/src/xrpld/*.cpp"
)
target_sources(xrpld PRIVATE ${sources})
target_include_directories(xrpld PRIVATE "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(xrpld PRIVATE xrpl.libxrpl rpcspec::rpcspec)
if(is_ci)
    # For tests that need to be excluded or run differently in CI.
    target_compile_definitions(xrpld PRIVATE XRPL_RUNNING_IN_CI)
endif()

rpcspec_generate_instantiations(
    OUT_VAR rpcspec_instantiations
    VALUE_TYPE "::json::Value"
    VIEW_HEADER "xrpld/rpc/detail/JsonObjectView.hpp"
    HANDLERS
        account_channels
        account_currencies
        account_info
        account_lines
        account_nfts
        account_offers
        amm_info
        book_changes
        book_offers
        deposit_authorized
        get_aggregate_price
        ledger
        nft_offers_common
        transaction_entry
)
target_sources(xrpld PRIVATE ${rpcspec_instantiations})

if(tests)
    file(
        GLOB_RECURSE sources
        CONFIGURE_DEPENDS
        "${PROJECT_SOURCE_DIR}/src/test/*.cpp"
    )
    target_sources(xrpld PRIVATE ${sources})
    target_compile_definitions(
        xrpld
        PRIVATE ENABLE_TESTS UNIT_TEST_REFERENCE_FEE=${UNIT_TEST_REFERENCE_FEE}
    )
endif()

if(voidstar)
    target_compile_options(xrpld PRIVATE -fsanitize-coverage=trace-pc-guard)
    # antithesis_instrumentation.h is not exported by antithesis-sdk-cpp.
    target_include_directories(
        xrpld
        SYSTEM
        PRIVATE "${PROJECT_SOURCE_DIR}/external/antithesis-sdk"
    )
endif()

# The xrpld headers are not in modules, so verify them against the executable.
xrpl_verify_headers(xrpld "${PROJECT_SOURCE_DIR}/src/xrpld")
if(tests)
    xrpl_verify_headers(xrpld "${PROJECT_SOURCE_DIR}/src/test")
endif()
