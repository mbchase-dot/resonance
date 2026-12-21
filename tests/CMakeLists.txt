include(FetchContent)
FetchContent_Declare(doctest
  GIT_REPOSITORY https://github.com/doctest/doctest.git
  GIT_TAG v2.4.12
  GIT_SHALLOW TRUE
  SYSTEM)
FetchContent_MakeAvailable(doctest)
# Third-party headers must not trip our -Werror (e.g. <ciso646> deprecation in newer libstdc++).
get_target_property(_doctest_inc doctest INTERFACE_INCLUDE_DIRECTORIES)
set_target_properties(doctest PROPERTIES INTERFACE_SYSTEM_INCLUDE_DIRECTORIES "${_doctest_inc}")

add_executable(res_tests
  test_main.cpp
  test_spsc_ring.cpp
  test_history_ring.cpp
  test_gain.cpp
  test_formats.cpp
  test_device_mock.cpp
  test_eq.cpp
  test_limiter.cpp
  test_geq_dither.cpp
  test_auto_preamp.cpp
  test_graph.cpp
  test_resampler.cpp
  test_rt_safety.cpp
  test_eq_import.cpp
  test_rack.cpp
  test_harness.cpp
  test_profile.cpp
  test_config_fuzz.cpp
  harness.cpp
  rt_guard.cpp
)
target_link_libraries(res_tests PRIVATE res_dsp res_config res_fx res_spatial res_ipc res_device doctest::doctest ${CMAKE_DL_LIBS})
res_set_warnings(res_tests)
add_test(NAME res_tests COMMAND res_tests)

find_package(Python3 COMPONENTS Interpreter)
if(Python3_FOUND)
  add_test(NAME no_os_headers_in_portable_modules
           COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tools/check_no_os_headers.py ${PROJECT_SOURCE_DIR})
endif()

# doctest 2.4.12 includes <ciso646>, which libstdc++ 15 flags with #warning under C++20.
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  target_compile_options(res_tests PRIVATE "-Wno-#warnings")
endif()
