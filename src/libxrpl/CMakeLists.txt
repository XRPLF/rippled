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
    protocol/BuildInfo.cpp
    PROPERTIES COMPILE_DEFINITIONS XRPLD_VERSION="${XRPLD_VERSION}"
)
# Keep digest.cpp out of the unity sources. Another file in the same unity
# source could include OpenSSL before its OPENSSL_SUPPRESS_DEPRECATED define.
set_source_files_properties(
    protocol/digest.cpp
    PROPERTIES SKIP_UNITY_BUILD_INCLUSION ON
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
    RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/*"
)
list(REMOVE_ITEM module_dirs CMakeLists.txt)
foreach(module IN LISTS module_dirs)
    if(NOT TARGET xrpl.libxrpl.${module})
        message(
            FATAL_ERROR
            "src/libxrpl/${module} is not a module, add it in ${CMAKE_CURRENT_LIST_FILE}"
        )
    endif()
    target_link_libraries(xrpl.libxrpl PUBLIC xrpl.libxrpl.${module})
endforeach()

# With the Rust crates, SHA-256 and SHA-512 use the RustCrypto sha2 kernels.
if(rust)
    target_compile_definitions(xrpl.libxrpl.protocol PRIVATE XRPL_DIGEST_RUST)
    target_link_libraries(xrpl.libxrpl PUBLIC rs_digest)
endif()
