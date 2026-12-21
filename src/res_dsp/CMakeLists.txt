add_library(res_dsp STATIC
  src/gain.cpp
  src/biquad.cpp
  src/parametric_eq.cpp
  src/limiter.cpp
  src/auto_preamp.cpp
  src/graphic_eq.cpp
  src/dither.cpp
  src/graph.cpp
  src/resampler.cpp
)
target_include_directories(res_dsp PUBLIC include)
res_set_warnings(res_dsp)
