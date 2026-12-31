cmake_minimum_required(VERSION 3.22)
project(panel_controller VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()

option(CONTROLLER_WERROR "Treat compiler warnings as errors" OFF)
option(CONTROLLER_SANITIZE "Build with AddressSanitizer and UBSan" OFF)

add_library(controller_options INTERFACE)
target_compile_options(controller_options INTERFACE
  -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion
  # The same commands on every machine: no fused multiply-add.
  -ffp-contract=off
  $<$<BOOL:${CONTROLLER_WERROR}>:-Werror>)
if(CONTROLLER_SANITIZE)
  target_compile_options(controller_options INTERFACE
    -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined)
  target_link_options(controller_options INTERFACE -fsanitize=address,undefined)
endif()

# The register map is the plant's header: one contract, one source. Only that
# header is taken from the plant, none of its code.
set(PANEL_REGISTERS_INCLUDE "${PROJECT_SOURCE_DIR}/../plant/include"
    CACHE PATH "Directory that holds panel/registers.hpp")
if(NOT EXISTS "${PANEL_REGISTERS_INCLUDE}/panel/registers.hpp")
  message(FATAL_ERROR "panel/registers.hpp not found in ${PANEL_REGISTERS_INCLUDE}")
endif()

# Control law and cycle: no sockets, no clock, no heap. This is the part that
# moves to the microcontroller.
add_library(control_logic src/session.cpp)
target_include_directories(control_logic PUBLIC include "${PANEL_REGISTERS_INCLUDE}")
target_link_libraries(control_logic PRIVATE controller_options)

# Modbus TCP on POSIX sockets.
add_library(control_link src/modbus_client.cpp)
target_link_libraries(control_link PUBLIC control_logic PRIVATE controller_options)

add_executable(controller apps/controller.cpp)
target_link_libraries(controller PRIVATE control_link controller_options)

include(CTest)
if(BUILD_TESTING)
  add_subdirectory(tests)
endif()
