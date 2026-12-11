#[===================================================================[
   memory allocator selection

   The allocator is linked through the 'opts' interface library, so this
   module must be included after XrplInterface.
#]===================================================================]

include(CompilationEnv)

if(jemalloc)
    # The sanitizer runtimes intercept the system allocator, which jemalloc
    # would replace.
    if(SANITIZERS_ENABLED)
        message(
            FATAL_ERROR
            "jemalloc cannot be used in a sanitizer build (SANITIZERS=${SANITIZERS}). "
            "Disable the jemalloc option, or build without sanitizers."
        )
    endif()
    find_package(jemalloc REQUIRED)
    # Code that depends on the allocator, such as trimming the heap, checks
    # XRPL_JEMALLOC.
    target_compile_definitions(opts INTERFACE XRPL_JEMALLOC)
    target_link_libraries(opts INTERFACE jemalloc::jemalloc)
    message(STATUS "Using jemalloc as the memory allocator")
endif()
