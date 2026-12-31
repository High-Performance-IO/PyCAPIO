cmake_minimum_required(VERSION 3.15)
project(PyCAPIO
        LANGUAGES CXX
        DESCRIPTION "Native integration of the CAPIO methodology within the python interpreter"
        VERSION 0.0.2
)

include(FetchContent)
include(GNUInstallDirs)

option(CAPIO_LOG "Enable log capabilities within CAPIO" OFF)

set(CAPIO_RELEASE_TAG "37d2b11f110002039a94a0a08879760db9c35b5f" CACHE STRING "Default CAPIO tag used to compile PyCAPIO.")

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

set(CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG} -Wall -pedantic -O0")
set(CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE} -O3")

FetchContent_Declare(
        pybind11
        GIT_REPOSITORY https://github.com/pybind/pybind11.git
        GIT_TAG v3.0.1
)

message(STATUS "Using CAPIO on tag ${CAPIO_RELEASE_TAG}")

FetchContent_Declare(
        capio
        GIT_REPOSITORY https://github.com/High-Performance-IO/capio.git
        GIT_TAG ${CAPIO_RELEASE_TAG}
)

set(CAPIO_LOG ${CAPIO_LOG} CACHE BOOL "" FORCE)
set(CAPIO_BUILD_POSIX FALSE CACHE BOOL "" FORCE)
set(CAPIO_BUILD_LIBCAPIO TRUE CACHE BOOL "" FORCE)
set(CAPIO_BUILD_SERVER TRUE CACHE BOOL "" FORCE)
set(CAPIO_BUILD_TESTS FALSE CACHE BOOL "" FORCE)

FetchContent_MakeAvailable(pybind11 capio)

if (NOT TARGET capio OR NOT TARGET capio_fs)
    message(FATAL_ERROR "CAPIO ${CAPIO_RELEASE_TAG} is too old: PyCAPIO needs its libcapio targets (capio and capio_fs)")
endif ()

# For the libraries of PyCAPIO only: CAPIO's targets are already configured above
set(CMAKE_CXX_VISIBILITY_PRESET hidden)
set(CMAKE_VISIBILITY_INLINES_HIDDEN ON)

if (SKBUILD_SCRIPTS_DIR)
    set(CAPIO_INSTALL_DIR ${SKBUILD_SCRIPTS_DIR})
else ()
    set(CAPIO_INSTALL_DIR bin)
endif ()

install(
        TARGETS capio_server
        RUNTIME DESTINATION ${CAPIO_INSTALL_DIR}
        COMPONENT pycapio
)

########################
# PYBIND11 TARGETS
########################

file(GLOB PYCAPIO_SOURCES CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/src/*.cpp")
if (APPLE)
    list(APPEND PYCAPIO_SOURCES "${CMAKE_SOURCE_DIR}/src/platform/macos.cpp")
else ()
    list(APPEND PYCAPIO_SOURCES "${CMAKE_SOURCE_DIR}/src/platform/linux.cpp")
endif ()
set_source_files_properties(${PYCAPIO_SOURCES} PROPERTIES COMPILE_OPTIONS
        "$<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall;-Wextra;-Wpedantic>")

# Replace CAPIO's CAPIO_VERSION with "<capio version> - PyCAPIO v<pycapio version>" in both CAPIO
# and PyCAPIO targets so the server banner, control queries, and extension modules agree
get_directory_property(_capio_base_version DIRECTORY "${capio_SOURCE_DIR}" DEFINITION PROJECT_VERSION)
get_directory_property(_capio_version_suffix DIRECTORY "${capio_SOURCE_DIR}" DEFINITION CAPIO_VERSION_SUFFIX)
set(PYCAPIO_CAPIO_VERSION "${_capio_base_version}${_capio_version_suffix} - PyCAPIO v${PROJECT_VERSION}")
foreach (_capio_dir "${capio_SOURCE_DIR}" "${capio_SOURCE_DIR}/capio/libcapio" "${capio_SOURCE_DIR}/capio/server")
    get_directory_property(_capio_dir_defs DIRECTORY "${_capio_dir}" COMPILE_DEFINITIONS)
    list(FILTER _capio_dir_defs EXCLUDE REGEX "^CAPIO_VERSION=")
    list(APPEND _capio_dir_defs "CAPIO_VERSION=\"${PYCAPIO_CAPIO_VERSION}\"")
    set_property(DIRECTORY "${_capio_dir}" PROPERTY COMPILE_DEFINITIONS ${_capio_dir_defs})
endforeach ()

get_directory_property(CAPIO_DEFINITIONS DIRECTORY "${capio_SOURCE_DIR}" COMPILE_DEFINITIONS)

# One variant of the module for each CAPIO non-interception client library: libcapio (memory) and
# libcapio_fs (file system). pycapio imports the one that CAPIO_VARIANT names: a process uses only
# one
function(pycapio_add_module TARGET_NAME CAPIO_LIB)
    pybind11_add_module(${TARGET_NAME} ${PYCAPIO_SOURCES})
    target_compile_definitions(${TARGET_NAME} PRIVATE
            ${CAPIO_DEFINITIONS}
            PYCAPIO_MODULE_NAME=${TARGET_NAME}
    )
    target_include_directories(${TARGET_NAME} PRIVATE
            ${CMAKE_SOURCE_DIR}/include
    )
    target_include_directories(${TARGET_NAME} SYSTEM PRIVATE
            ${capio_SOURCE_DIR}/capio
    )
    target_link_libraries(${TARGET_NAME} PRIVATE ${CAPIO_LIB})
    if (APPLE)
        set_target_properties(${TARGET_NAME} PROPERTIES INSTALL_RPATH "@loader_path")
    else ()
        set_target_properties(${TARGET_NAME} PROPERTIES INSTALL_RPATH "$ORIGIN")
    endif ()
endfunction()

pycapio_add_module(_pycapio_memory capio)
pycapio_add_module(_pycapio_fs capio_fs)

message(STATUS "CAPIO_PREFIX = ${capio_SOURCE_DIR}")

install(
        TARGETS _pycapio_memory _pycapio_fs capio capio_fs
        LIBRARY DESTINATION pycapio
        COMPONENT pycapio
)
