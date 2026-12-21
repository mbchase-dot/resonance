# Profiles and Equalizer APO / AutoEQ import/export (UI-2). Portable: no OS headers.
add_library(res_config STATIC
  src/eq_profile.cpp
)
target_include_directories(res_config PUBLIC include)
target_link_libraries(res_config PUBLIC res_dsp)
res_set_warnings(res_config)
