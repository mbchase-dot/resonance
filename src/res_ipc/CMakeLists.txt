# Shared-memory layout between the tray and the APO (architecture section 5).
add_library(res_ipc INTERFACE)
target_include_directories(res_ipc INTERFACE include)
target_link_libraries(res_ipc INTERFACE res_dsp)
