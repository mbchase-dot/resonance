# Effects rack (FX-1) and, from M4, the effects themselves. Portable: no OS headers.
add_library(res_fx STATIC
  src/rack.cpp
)
target_include_directories(res_fx PUBLIC include)
target_link_libraries(res_fx PUBLIC res_dsp)
res_set_warnings(res_fx)
