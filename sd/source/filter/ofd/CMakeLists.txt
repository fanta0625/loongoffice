cmake_minimum_required(VERSION 3.20)
project(loongoffice_ofdedit LANGUAGES C CXX)

find_program(PATCH_EXECUTABLE patch REQUIRED)
set(OFD_ENGINE_SOURCE "" CACHE PATH "Path to the pinned OFD engine sources")
if(NOT EXISTS "${OFD_ENGINE_SOURCE}/include/ofd.h")
    message(FATAL_ERROR "Set OFD_ENGINE_SOURCE to the source at OFD_EDIT_ENGINE_COMMIT in debian/vendor-sources.lock")
endif()

# Apply the editable importer patch to a private copy of its pinned parser.
# The public ofd-engine source tree and its raster library are built separately.
set(engine "${CMAKE_CURRENT_BINARY_DIR}/engine")
foreach(file CMakeLists.txt include/ofd.h src/internal.hpp src/document.cpp
             src/render.cpp src/overlays.cpp src/integrity.cpp src/encryption.cpp
             src/jbig2.cpp tools/ofd-render.cpp)
    configure_file("${OFD_ENGINE_SOURCE}/${file}" "${engine}/${file}" COPYONLY)
endforeach()
set(patch "${CMAKE_CURRENT_SOURCE_DIR}/editable-renderer.patch")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${patch}")
execute_process(
    COMMAND "${PATCH_EXECUTABLE}" --batch --forward --fuzz=0 -p1 -i "${patch}"
    WORKING_DIRECTORY "${engine}"
    COMMAND_ERROR_IS_FATAL ANY)

set(BUILD_TESTING OFF)
set(OFD_BUILD_DEMO OFF)
add_subdirectory("${engine}" engine-build EXCLUDE_FROM_ALL)
find_package(PkgConfig REQUIRED)
pkg_check_modules(CAIRO_SVG REQUIRED IMPORTED_TARGET cairo-svg)
target_link_libraries(ofd PRIVATE PkgConfig::CAIRO_SVG)
target_compile_definitions(ofd PRIVATE
    ofd_abi_version=lo_ofd_edit_abi_version
    ofd_open_file=lo_ofd_edit_open
    ofd_close_document=lo_ofd_edit_close
    ofd_page_count=lo_ofd_edit_page_count
    ofd_load_page=lo_ofd_edit_load_page
    ofd_close_page=lo_ofd_edit_close_page
    ofd_page_size=lo_ofd_edit_page_size
    ofd_visit_navigation=lo_ofd_edit_visit_navigation
    ofd_visit_page_objects_v10=lo_ofd_edit_visit_page_v10)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(exports "${CMAKE_CURRENT_SOURCE_DIR}/exports.map")
    target_link_options(ofd PRIVATE "-Wl,--version-script=${exports}")
    set_property(TARGET ofd APPEND PROPERTY LINK_DEPENDS "${exports}")
endif()
set_target_properties(ofd PROPERTIES
    OUTPUT_NAME loongofdedit
    PREFIX "lib"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
add_custom_target(loongofdedit ALL DEPENDS ofd)
