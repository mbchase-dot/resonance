# Device layer (PLT-1..3): enumeration, supported formats, hot-plug.
# Portable API and logic in src/; the WASAPI backend in win/ (only OS code in this module).
add_library(res_device STATIC
  src/formats.cpp
)
target_include_directories(res_device PUBLIC include)
res_set_warnings(res_device)

if(WIN32)
  target_sources(res_device PRIVATE win/wasapi_backend.cpp win/format_writer.cpp)
  target_compile_definitions(res_device PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
  target_link_libraries(res_device PRIVATE ole32 uuid ksuser)
  add_executable(resdev tools/resdev.cpp)
  target_compile_definitions(resdev PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
  target_link_libraries(resdev PRIVATE res_device ole32)
  res_set_warnings(resdev)
else()
  target_sources(res_device PRIVATE src/null_backend.cpp)
endif()
