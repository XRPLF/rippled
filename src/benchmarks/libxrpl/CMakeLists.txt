find_package(benchmark REQUIRED)

add_custom_target(xrpl.benchmarks)

# One benchmark executable per module,
# with sources in ${module}/ or ${module}.cpp.
# `benchmark_main` supplies a `main()` that parses the standard Google Benchmark command line.
foreach(module nodestore shamap beast core)
    set(target xrpl.bench.${module})
    file(
        GLOB_RECURSE sources
        CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/${module}/*.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/${module}.cpp"
    )
    add_executable(${target} ${sources})
    # Google Benchmark's static registrars are internal-linkage entities,
    # which collide in a unity translation unit.
    set_target_properties(${target} PROPERTIES UNITY_BUILD OFF)
    # The benchmark's own headers are included as <benchmarks/libxrpl/${module}/...>.
    xrpl_isolate_headers(
        ${target}
        "${PROJECT_SOURCE_DIR}/src"
        "${CMAKE_CURRENT_SOURCE_DIR}/${module}"
        PRIVATE
    )
    target_link_libraries(
        ${target}
        PRIVATE benchmark::benchmark_main xrpl.libxrpl
    )
    add_dependencies(xrpl.benchmarks ${target})
endforeach()
