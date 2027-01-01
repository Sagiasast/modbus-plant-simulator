cmake_minimum_required(VERSION 3.22)
project(panel_plant VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()

option(PLANT_WERROR "Treat compiler warnings as errors" OFF)
option(PLANT_SANITIZE "Build with AddressSanitizer and UBSan" OFF)
option(PLANT_TSAN "Build with ThreadSanitizer" OFF)

add_library(plant_options INTERFACE)
target_compile_options(plant_options INTERFACE
  -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion
  # Bit-identical results across runs and machines: no fused multiply-add.
  -ffp-contract=off
  $<$<BOOL:${PLANT_WERROR}>:-Werror>)
if(PLANT_SANITIZE)
  target_compile_options(plant_options INTERFACE
    -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined)
  target_link_options(plant_options INTERFACE -fsanitize=address,undefined)
endif()
if(PLANT_TSAN)
  target_compile_options(plant_options INTERFACE -fsanitize=thread -fno-omit-frame-pointer)
  target_link_options(plant_options INTERFACE -fsanitize=thread)
endif()

# The model: pure computation, no I/O, no threads.
add_library(panel_line
  src/chemistry.cpp
  src/column.cpp
  src/line.cpp
  src/saw.cpp)
target_include_directories(panel_line PUBLIC include)
target_link_libraries(panel_line PRIVATE plant_options)

# The service around it: register map, fixed-rate loop, Modbus TCP.
find_package(Threads REQUIRED)
add_library(plant_service
  src/exchange.cpp
  src/modbus.cpp
  src/modbus_server.cpp
  src/registers.cpp
  src/runner.cpp)
target_link_libraries(plant_service PUBLIC panel_line Threads::Threads PRIVATE plant_options)

add_executable(plant_headless apps/plant_headless.cpp)
target_link_libraries(plant_headless PRIVATE panel_line plant_options)

add_executable(plant_server apps/plant_server.cpp)
target_link_libraries(plant_server PRIVATE plant_service plant_options)

include(CTest)
if(BUILD_TESTING)
  add_subdirectory(tests)
endif()
