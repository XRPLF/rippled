# cspell:words advapi comdlg odbccp oleaut shlwapi winspool wuninitialized
#[===================================================================[
   Third-party dependencies of libxrpl, all provided by Conan.

   They are collected in the 'xrpl.dependencies' interface library.
#]===================================================================]

include_guard(GLOBAL)
include(CompilationEnv)
include(Options)

set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)
find_package(
    Boost
    REQUIRED
    COMPONENTS
        chrono
        container
        context
        date_time
        filesystem
        json
        process
        program_options
        regex
        thread
)
find_package(date REQUIRED)
find_package(ed25519 REQUIRED)
find_package(FastFloat REQUIRED)
find_package(gRPC REQUIRED)
find_package(lz4 REQUIRED)
find_package(mpt-crypto REQUIRED)
find_package(nudb REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(Protobuf REQUIRED)
find_package(secp256k1 REQUIRED)
find_package(SOCI REQUIRED)
find_package(SQLite3 REQUIRED)
find_package(xxHash REQUIRED)
find_package(xrpl-rpc-spec REQUIRED)

add_library(xrpl.dependencies INTERFACE)
target_link_libraries(
    xrpl.dependencies
    INTERFACE
        absl::random_random
        Boost::headers
        Boost::chrono
        Boost::container
        Boost::context
        Boost::date_time
        Boost::filesystem
        Boost::json
        Boost::process
        Boost::program_options
        Boost::regex
        Boost::thread
        date::date
        ed25519::ed25519
        FastFloat::fast_float
        lz4::lz4
        mpt-crypto::mpt-crypto
        NuDB::nudb
        OpenSSL::Crypto
        OpenSSL::SSL
        secp256k1::secp256k1
        soci::soci
        SQLite::SQLite3
        Threads::Threads
        xxHash::xxhash
        ${CMAKE_DL_LIBS}
        $<$<BOOL:${is_linux}>:rt>
)
if(is_msvc)
    target_link_libraries(
        xrpl.dependencies
        INTERFACE
            legacy_stdio_definitions.lib
            Shlwapi
            kernel32
            user32
            gdi32
            winspool
            comdlg32
            advapi32
            shell32
            ole32
            oleaut32
            uuid
            odbc32
            odbccp32
            crypt32
    )
endif()

target_compile_definitions(
    xrpl.dependencies
    INTERFACE
        BOOST_ASIO_DISABLE_HANDLER_TYPE_REQUIREMENTS
        BOOST_ASIO_USE_TS_EXECUTOR_AS_DEFAULT
        BOOST_CONTAINER_FWD_BAD_DEQUE
)
if(boost_show_deprecated)
    target_compile_definitions(
        xrpl.dependencies
        INTERFACE BOOST_ASIO_NO_DEPRECATED BOOST_FILESYSTEM_NO_DEPRECATED
    )
else()
    target_compile_definitions(
        xrpl.dependencies
        INTERFACE BOOST_BEAST_ALLOW_DEPRECATED BOOST_FILESYSTEM_DEPRECATED
    )
endif()

# GCC 14+ has a false positive -Wuninitialized warning in Boost.Coroutine2's state.hpp,
# see https://gcc.gnu.org/bugzilla/show_bug.cgi?id=119388
if(is_gcc AND CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL 14)
    target_compile_options(xrpl.dependencies INTERFACE -Wno-uninitialized)
endif()

# Boost.Context's ucontext backend tells ASan about coroutine stack switches,
# preventing false positive stack-use-after-scope errors.
# These defines must match what Boost was compiled with (see conan/profiles/sanitizers).
if(SANITIZERS MATCHES "address")
    target_compile_definitions(
        xrpl.dependencies
        INTERFACE BOOST_USE_ASAN BOOST_USE_UCONTEXT
    )
endif()

if(rocksdb)
    find_package(RocksDB REQUIRED)
    target_link_libraries(xrpl.dependencies INTERFACE RocksDB::rocksdb)
    target_compile_definitions(
        xrpl.dependencies
        INTERFACE XRPL_ROCKSDB_AVAILABLE=1
    )
endif()

if(jemalloc)
    find_package(jemalloc REQUIRED)
    # Code that depends on the allocator, such as trimming the heap,
    # checks XRPL_JEMALLOC.
    target_link_libraries(xrpl.dependencies INTERFACE jemalloc::jemalloc)
    target_compile_definitions(xrpl.dependencies INTERFACE XRPL_JEMALLOC)
    message(STATUS "Using jemalloc as the memory allocator")
endif()

if(voidstar)
    add_subdirectory(
        "${PROJECT_SOURCE_DIR}/external/antithesis-sdk"
        "${PROJECT_BINARY_DIR}/external/antithesis-sdk"
    )
    target_link_libraries(xrpl.dependencies INTERFACE antithesis-sdk-cpp)
endif()
