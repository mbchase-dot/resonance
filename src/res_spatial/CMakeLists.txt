# Spatializer (HRTF, SOFA, crossfeed, virtual speakers). Interface-only until M4.
add_library(res_spatial INTERFACE)
target_include_directories(res_spatial INTERFACE include)
target_link_libraries(res_spatial INTERFACE res_dsp)
