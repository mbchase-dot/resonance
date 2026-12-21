# Profiles (TOML), Equalizer APO / AutoEQ import/export (UI-2). Portable: no OS headers.
include(FetchContent)
FetchContent_Declare(tomlplusplus
  GIT_REPOSITORY https://github.com/marzer/tomlplusplus.git
  GIT_TAG v3.4.0
  GIT_SHALLOW TRUE
  SYSTEM)
FetchContent_MakeAvailable(tomlplusplus)

add_library(res_config STATIC
  src/detail.cpp
  src/eq_profile.cpp
  src/profile.cpp
  src/toml_reader.cpp
)
target_include_directories(res_config PUBLIC include)
target_link_libraries(res_config PUBLIC res_dsp PRIVATE tomlplusplus::tomlplusplus)
res_set_warnings(res_config)
