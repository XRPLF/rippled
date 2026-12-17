#[===================================================================[
   The 'xrpl.libpb' library, generated from include/xrpl/proto.

   It cannot be part of a unity build,
   because all the generated sources define `static const` variables with the same names.

   The .proto files import each other relative to include/xrpl/proto,
   so the generated files include each other
   relative to the xrpl/proto subdirectory of the output directory,
   while consumers include them as <xrpl/proto/...>.
   Both directories are therefore include directories, before and after install.
#]===================================================================]

include_guard(GLOBAL)
include(GNUInstallDirs)
include(CompilationEnv)
include(Dependencies)

set(proto_dir "${PROJECT_SOURCE_DIR}/include/xrpl/proto")
set(pb_dir "${PROJECT_BINARY_DIR}/pb-xrpl.libpb")
file(MAKE_DIRECTORY "${pb_dir}/xrpl/proto")
configure_file(
    "${PROJECT_SOURCE_DIR}/cmake/generated.clang-tidy"
    "${pb_dir}/.clang-tidy"
    COPYONLY
)

add_library(xrpl.libpb)
set_target_properties(xrpl.libpb PROPERTIES UNITY_BUILD OFF)

file(GLOB_RECURSE grpc_protos CONFIGURE_DEPENDS "${proto_dir}/org/*.proto")
protobuf_generate(
    TARGET xrpl.libpb
    LANGUAGE cpp
    IMPORT_DIRS "${proto_dir}"
    PROTOC_OUT_DIR "${pb_dir}/xrpl/proto"
    PROTOS "${proto_dir}/xrpl.proto" ${grpc_protos}
)
protobuf_generate(
    TARGET xrpl.libpb
    LANGUAGE grpc
    IMPORT_DIRS "${proto_dir}"
    PROTOC_OUT_DIR "${pb_dir}/xrpl/proto"
    PROTOS ${grpc_protos}
    PLUGIN protoc-gen-grpc=$<TARGET_FILE:gRPC::grpc_cpp_plugin>
    GENERATE_EXTENSIONS .grpc.pb.h .grpc.pb.cc
)

target_include_directories(
    xrpl.libpb
    SYSTEM
    PUBLIC
        $<BUILD_INTERFACE:${pb_dir}>
        $<BUILD_INTERFACE:${pb_dir}/xrpl/proto>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/xrpl/proto>
)
target_compile_options(
    xrpl.libpb
    PUBLIC $<$<BOOL:${is_msvc}>:-wd4996>
    PRIVATE
        $<$<BOOL:${is_msvc}>:-wd4065>
        $<$<NOT:$<BOOL:${is_msvc}>>:-Wno-deprecated-declarations>
)
target_link_libraries(xrpl.libpb PUBLIC protobuf::libprotobuf gRPC::grpc++)

install(
    DIRECTORY "${pb_dir}/"
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
    COMPONENT development
    FILES_MATCHING
    PATTERN "*.h"
)
