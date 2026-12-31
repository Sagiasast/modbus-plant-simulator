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

find_package(Threads REQUIRED)
add_executable(controller_tests
  codec_test.cpp
  line_controller_test.cpp
  modbus_client_test.cpp
  pi_test.cpp
  session_test.cpp)
target_link_libraries(controller_tests PRIVATE
  control_link controller_options GTest::gtest_main Threads::Threads)
gtest_discover_tests(controller_tests)
