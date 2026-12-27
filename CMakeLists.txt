cmake_minimum_required(VERSION 3.15)
project(PyCAPIO
        LANGUAGES CXX
        DESCRIPTION "Native integration of the CAPIO methodology within the python interpreter"
        VERSION 0.0.2
)

include(FetchContent)
include(ExternalProject)
include(GNUInstallDirs)

option(CAPIO_LOG "Enable log capabilities within the CAPIO communication queues and libcapio adapter" OFF)

set(CAPIO_RELEASE_TAG "d78e066dc6545d69089303f1613288984176d63d" CACHE STRING "Default CAPIO tag used to compile PyCAPIO.")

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
        CMAKE_ARGS
        -DCMAKE_BUILD_TYPE=${CMAKE_BUILD_TYPE}
)

set(CAPIO_LOG ${CAPIO_LOG} CACHE BOOL "" FORCE)
set(CAPIO_BUILD_POSIX False CACHE BOOL "" FORCE)

FetchContent_MakeAvailable(pybind11 capio)

# For the libraries of PyCAPIO only: with it, the server does not link on macOS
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
)
########################
# PYBIND11 TARGETS
########################

# The classes of CAPIO's posix component, compiled as they are. Not its libcapio_posix.cpp, which
# hooks the system calls of the process: PyCAPIO calls the handlers itself, and include/compat
# stands in for syscall_intercept.
file(GLOB CAPIO_CLIENT_SOURCES CONFIGURE_DEPENDS "${capio_SOURCE_DIR}/capio/posix/src/*.cpp")
if (NOT CAPIO_CLIENT_SOURCES OR NOT EXISTS "${capio_SOURCE_DIR}/capio/posix/utils/kernel.hpp")
    message(FATAL_ERROR "CAPIO ${CAPIO_RELEASE_TAG} is too old: PyCAPIO needs the handler classes of its posix component, and their Kernel")
endif ()

file(GLOB PYCAPIO_SOURCES CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/src/*.cpp" "${CMAKE_SOURCE_DIR}/src/client/*.cpp")
set_source_files_properties(${PYCAPIO_SOURCES} PROPERTIES COMPILE_OPTIONS
        "$<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall;-Wextra;-Wpedantic>")

# Definitions that CAPIO makes for its own directory (e.g. CAPIO_SYSCALL_TABLE_SIZE)
get_directory_property(CAPIO_DEFINITIONS DIRECTORY "${capio_SOURCE_DIR}" COMPILE_DEFINITIONS)

set(PYCAPIO_LOG_ENABLED FALSE)
if (CAPIO_LOG AND CMAKE_BUILD_TYPE STREQUAL "Debug")
    set(PYCAPIO_LOG_ENABLED TRUE)
endif ()

# CAPIO's posix component is written for Linux: on macOS, include/interface/macos.hpp gives it the
# names it uses, include/interface/macos the headers, and src/interface/macos.cpp is its Kernel, in
# place of the one of CAPIO, which makes the system calls of Linux
set(PYCAPIO_COMPAT_SOURCES)
set(PYCAPIO_COMPAT_INCLUDES "${CMAKE_SOURCE_DIR}/include/compat")
set(PYCAPIO_COMPAT_OPTIONS)
set(PYCAPIO_COMPAT_LIBRARIES rt)
if (APPLE)
    set(PYCAPIO_COMPAT_SOURCES "${CMAKE_SOURCE_DIR}/src/interface/macos.cpp")
    list(REMOVE_ITEM CAPIO_CLIENT_SOURCES "${capio_SOURCE_DIR}/capio/posix/src/kernel.cpp")
    list(PREPEND PYCAPIO_COMPAT_INCLUDES "${CMAKE_SOURCE_DIR}/include/interface/macos")
    set(PYCAPIO_COMPAT_OPTIONS "SHELL:-include interface/macos.hpp")
    set(PYCAPIO_COMPAT_LIBRARIES)
    list(APPEND CAPIO_DEFINITIONS CAPIO_SYSCALL_TABLE_SIZE=512) # more than the numbers of the header
endif ()

# One variant of the module, as CAPIO builds its client: from the same sources, with files in the
# memory of the server (MEM_STREAM 1) or on the file system (0). pycapio imports the one that
# CAPIO_VARIANT names: a process uses only one
function(pycapio_add_module TARGET_NAME MEM_STREAM)
    pybind11_add_module(${TARGET_NAME}
            ${PYCAPIO_SOURCES}
            ${CAPIO_CLIENT_SOURCES}
            ${PYCAPIO_COMPAT_SOURCES}
    )
    target_compile_definitions(${TARGET_NAME} PRIVATE
            ${CAPIO_DEFINITIONS}
            __CAPIO_POSIX
            CAPIO_MEM_STREAM=${MEM_STREAM}
            PYCAPIO_MODULE_NAME=${TARGET_NAME}
    )
    target_include_directories(${TARGET_NAME} PRIVATE
            ${CMAKE_SOURCE_DIR}/include
            ${PYCAPIO_COMPAT_INCLUDES}
    )
    target_compile_options(${TARGET_NAME} PRIVATE ${PYCAPIO_COMPAT_OPTIONS})
    target_include_directories(${TARGET_NAME} SYSTEM PRIVATE
            ${capio_SOURCE_DIR}/capio
            ${capio_SOURCE_DIR}/capio/posix
    )
    target_link_libraries(${TARGET_NAME} PRIVATE ${PYCAPIO_COMPAT_LIBRARIES})
    calf_enable_log(${TARGET_NAME} ${PYCAPIO_LOG_ENABLED})
    calf_set_component(${TARGET_NAME} "pycapio")
    calf_set_default_log_dir(${TARGET_NAME} "./capio_logs")
endfunction()

pycapio_add_module(_pycapio_memory 1)
pycapio_add_module(_pycapio_fs 0)

message(STATUS "CAPIO_PREFIX = ${capio_SOURCE_DIR}")

install(
        TARGETS _pycapio_memory _pycapio_fs
        LIBRARY DESTINATION pycapio
)
