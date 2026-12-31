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
  line_test.cpp)
target_link_libraries(plant_tests PRIVATE panel_line plant_options GTest::gtest_main)
gtest_discover_tests(plant_tests)
