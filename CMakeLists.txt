cmake_minimum_required(VERSION 3.24)
project(Resonance VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(RES_BUILD_TESTS "Build unit tests" ON)
option(RES_WARNINGS_AS_ERRORS "Treat warnings as errors" ON)

# Common warning flags, applied per target via res_set_warnings().
function(res_set_warnings target)
  if(MSVC)
    target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8)
    if(RES_WARNINGS_AS_ERRORS)
      target_compile_options(${target} PRIVATE /WX)
    endif()
  else()
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wno-sign-conversion)
    if(RES_WARNINGS_AS_ERRORS)
      target_compile_options(${target} PRIVATE -Werror)
    endif()
  endif()
endfunction()

# Portable modules: no OS headers allowed (checked by tools/check_no_os_headers.py).
add_subdirectory(src/res_dsp)
add_subdirectory(src/res_fx)
add_subdirectory(src/res_spatial)
add_subdirectory(src/res_config)
add_subdirectory(src/res_ipc)
add_subdirectory(src/res_device)

# Windows-only modules.
if(WIN32)
  add_subdirectory(src/res_apo)
  add_subdirectory(src/res_tray)
  add_subdirectory(src/res_setup)
endif()

if(RES_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
