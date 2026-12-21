include(FetchContent)
FetchContent_Declare(doctest
  GIT_REPOSITORY https://github.com/doctest/doctest.git
  GIT_TAG v2.4.12
  GIT_SHALLOW TRUE
  SYSTEM)
FetchContent_MakeAvailable(doctest)

add_executable(res_tests
  test_main.cpp
  test_spsc_ring.cpp
  test_gain.cpp
  test_formats.cpp
  test_device_mock.cpp
)
target_link_libraries(res_tests PRIVATE res_dsp res_fx res_spatial res_ipc res_device doctest::doctest)
res_set_warnings(res_tests)
add_test(NAME res_tests COMMAND res_tests)

find_package(Python3 COMPONENTS Interpreter)
if(Python3_FOUND)
  add_test(NAME no_os_headers_in_portable_modules
           COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tools/check_no_os_headers.py ${PROJECT_SOURCE_DIR})
endif()
