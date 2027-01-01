# Use the system GoogleTest when it is installed (Docker image, CI), otherwise
# fetch a pinned release.
find_package(GTest QUIET)
if(NOT GTest_FOUND)
  include(FetchContent)
  FetchContent_Declare(googletest
    GIT_REPOSITORY https://github.com/google/googletest.git
    GIT_TAG v1.15.2
    GIT_SHALLOW TRUE)
  set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
  FetchContent_MakeAvailable(googletest)
endif()
include(GoogleTest)

add_executable(plant_tests
  chemistry_test.cpp
  column_test.cpp
  line_test.cpp
  modbus_test.cpp
  registers_test.cpp
  runner_test.cpp
  saw_test.cpp
  server_test.cpp)
target_link_libraries(plant_tests PRIVATE plant_service plant_options GTest::gtest_main)
# The generated register map files are checked against the code.
target_compile_definitions(plant_tests PRIVATE
  PANEL_REGISTER_MAP_DOC="${PROJECT_SOURCE_DIR}/../../docs/register-map.md"
  PANEL_REGISTER_MAP_GO="${PROJECT_SOURCE_DIR}/../gateway/internal/registers/registers_gen.go")
gtest_discover_tests(plant_tests)

# The allocation test replaces global operator new, so it lives in its own
# binary. The sanitizers install their own allocator hooks, skip it there.
if(NOT PLANT_SANITIZE AND NOT PLANT_TSAN)
  add_executable(plant_allocation_test allocation_test.cpp)
  target_link_libraries(plant_allocation_test PRIVATE plant_service plant_options GTest::gtest_main)
  gtest_discover_tests(plant_allocation_test)
endif()
