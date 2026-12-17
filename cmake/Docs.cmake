# cspell:words cppreference plantuml tagfile tagfiles
#[===================================================================[
   The 'docs' target, configured with the docs_only option.
#]===================================================================]

include_guard(GLOBAL)
include(Options)

if(NOT docs_only)
    return()
endif()

find_package(Doxygen)
if(NOT TARGET Doxygen::doxygen)
    message(STATUS "Doxygen not found; 'docs' target not available")
    return()
endif()

set(docs_dir "${PROJECT_BINARY_DIR}/docs")
set(doxyfile "${PROJECT_SOURCE_DIR}/docs/Doxyfile")
set(index_file "${docs_dir}/html/index.html")

file(
    GLOB_RECURSE doxygen_input
    CONFIGURE_DEPENDS
    "${PROJECT_SOURCE_DIR}/*.md"
    "${PROJECT_SOURCE_DIR}/include/*.h"
    "${PROJECT_SOURCE_DIR}/include/*.cpp"
    "${PROJECT_SOURCE_DIR}/src/*.h"
    "${PROJECT_SOURCE_DIR}/src/*.cpp"
)
foreach(file IN LISTS doxygen_input)
    cmake_path(IS_PREFIX PROJECT_BINARY_DIR "${file}" in_build_dir)
    if(in_build_dir)
        list(REMOVE_ITEM doxygen_input "${file}")
    endif()
endforeach()

find_file(
    plantuml_jar
    plantuml.jar
    PATH_SUFFIXES share/plantuml
    DOC "PlantUML jar used by doxygen"
)
find_program(dot_executable dot DOC "Graphviz dot used by doxygen")
set(dot_dir "")
if(dot_executable)
    cmake_path(GET dot_executable PARENT_PATH dot_dir)
endif()

# https://en.cppreference.com/w/Cppreference:Archives
set(tagfile "${docs_dir}/cppreference-doxygen-web.tag.xml")
set(download_script "${docs_dir}/download-cppreference.cmake")
file(
    WRITE "${download_script}"
    "file(DOWNLOAD
    https://github.com/PeterFeicht/cppreference-doc/releases/download/v20250209/html-book-20250209.zip
    \"${docs_dir}/cppreference.zip\"
    EXPECTED_HASH MD5=bda585f72fbca4b817b29a3d5746567b)
file(ARCHIVE_EXTRACT INPUT \"${docs_dir}/cppreference.zip\" DESTINATION \"${docs_dir}\")
"
)
add_custom_command(
    OUTPUT "${tagfile}"
    COMMAND "${CMAKE_COMMAND}" -P "${download_script}"
    WORKING_DIRECTORY "${docs_dir}"
    VERBATIM
)

add_custom_command(
    OUTPUT "${index_file}"
    COMMAND
        "${CMAKE_COMMAND}" -E env "DOXYGEN_OUTPUT_DIRECTORY=${docs_dir}"
        "DOXYGEN_INCLUDE_PATH=${PROJECT_SOURCE_DIR}/src"
        "DOXYGEN_TAGFILES=${tagfile}=http://en.cppreference.com/w/"
        "DOXYGEN_PLANTUML_JAR_PATH=$<$<BOOL:${plantuml_jar}>:${plantuml_jar}>"
        "DOXYGEN_DOT_PATH=${dot_dir}" "$<TARGET_FILE:Doxygen::doxygen>"
        "${doxyfile}"
    WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
    DEPENDS ${doxygen_input} "${doxyfile}" "${tagfile}"
    VERBATIM
)
add_custom_target(docs DEPENDS "${index_file}")
