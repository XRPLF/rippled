add_executable(xrpld)
patch_nix_binary(xrpld)
set_target_properties(
    xrpld
    PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}"
)
# A parent project builds xrpld only on request.
if(NOT PROJECT_IS_TOP_LEVEL)
    set_target_properties(
        xrpld
        PROPERTIES EXCLUDE_FROM_ALL ON EXCLUDE_FROM_DEFAULT_BUILD ON
    )
endif()
file(GLOB_RECURSE sources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp")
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
xrpl_verify_headers(xrpld "${CMAKE_CURRENT_SOURCE_DIR}")
if(tests)
    xrpl_verify_headers(xrpld "${PROJECT_SOURCE_DIR}/src/test")
endif()
