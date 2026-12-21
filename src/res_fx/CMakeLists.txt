# Effects rack (FX-1 onward). Interface-only until M2.
add_library(res_fx INTERFACE)
target_include_directories(res_fx INTERFACE include)
target_link_libraries(res_fx INTERFACE res_dsp)
