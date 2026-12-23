# Standalone build for the QtScrcpy MCP stdio server.
#
# This is intentionally self-contained so the MCP module can be built and
# tested independently without modifying the top-level QtScrcpy/CMakeLists.txt
# (which the implementation task forbids touching). Integration into the main
# build is a one-liner the integrator adds to QtScrcpy/CMakeLists.txt:
#
#     add_subdirectory(mcp)
#
# The MCP server executable is mutually exclusive with the GUI executable:
# the stdio server owns stdin and cannot share the GUI event loop.

cmake_minimum_required(VERSION 3.19 FATAL_ERROR)

project(QtScrcpyMcp VERSION 1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 11)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

# Reuse the parent project's Qt discovery if available; otherwise find Qt here.
if(NOT DEFINED QT_DESIRED_VERSION)
    find_package(QT NAMES Qt6 Qt5 REQUIRED COMPONENTS Core)
    set(QT_DESIRED_VERSION ${QT_VERSION_MAJOR})
endif()
find_package(Qt${QT_DESIRED_VERSION} REQUIRED COMPONENTS Core Gui Widgets Network)

# The MCP server depends on QtScrcpyCore (for qsc::AdbProcess and
# qsc::IDeviceManage). QtScrcpyCore is built by QtScrcpy/CMakeLists.txt via
# add_subdirectory(QtScrcpyCore). When building standalone, expect the parent
# project to have already added QtScrcpyCore; here we just link against it.
add_executable(QtScrcpyMcp
    mcp_main.cpp
    mcp_server.cpp
    mcp_server.h
    mcp_tools.cpp
    mcp_tools.h
)

target_include_directories(QtScrcpyMcp PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/..
    ${CMAKE_CURRENT_SOURCE_DIR}/../QtScrcpyCore/include
    ${CMAKE_CURRENT_SOURCE_DIR}/../QtScrcpyCore/src/adb
    ${CMAKE_CURRENT_SOURCE_DIR}/../QtScrcpyCore/src/devicemanage
    ${CMAKE_CURRENT_SOURCE_DIR}/../util
)

target_link_libraries(QtScrcpyMcp PRIVATE
    Qt${QT_DESIRED_VERSION}::Core
    Qt${QT_DESIRED_VERSION}::Gui
    Qt${QT_DESIRED_VERSION}::Widgets
    Qt${QT_DESIRED_VERSION}::Network
    QtScrcpyCore
)

# Output next to the GUI binary for convenience.
set_target_properties(QtScrcpyMcp PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../output/mcp"
)
