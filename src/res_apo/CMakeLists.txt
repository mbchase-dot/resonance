# Windows-only. Spike S1: minimal test APO (-6 dB) and its helper tool. The product APO
# comes in M3 and will replace these.
add_library(res_s1_apo SHARED win/s1_apo.cpp win/s1_apo.def)
set_target_properties(res_s1_apo PROPERTIES OUTPUT_NAME ResonanceS1Apo PREFIX "")
target_compile_definitions(res_s1_apo PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(res_s1_apo PRIVATE ole32 advapi32 uuid)
if(MINGW)
  # audiodg.exe must not need MinGW runtime DLLs.
  # Without a time stamp the same source gives the same file, so its SHA-256 can be checked.
  target_link_options(res_s1_apo PRIVATE -static -static-libgcc -static-libstdc++ -Wl,--no-insert-timestamp)
endif()
res_set_warnings(res_s1_apo)

add_executable(s1tool win/s1tool.cpp win/s1_audio.cpp win/s1_env.cpp win/s1_probe.cpp win/s1_regfx.cpp win/s1_run3.cpp
                      win/s1_selftest.cpp win/s1_userread.cpp win/s1_workdir.cpp)
target_compile_definitions(s1tool PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(s1tool PRIVATE ole32 advapi32 user32 uuid)
if(MINGW)
  target_link_options(s1tool PRIVATE -municode -Wl,--no-insert-timestamp)
endif()
res_set_warnings(s1tool)
