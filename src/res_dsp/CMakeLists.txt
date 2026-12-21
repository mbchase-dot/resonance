add_library(res_dsp STATIC
  src/gain.cpp
  src/biquad.cpp
  src/parametric_eq.cpp
)
target_include_directories(res_dsp PUBLIC include)
res_set_warnings(res_dsp)
