# Console smoke test for src/capture/window_size_fix (shows test windows; needs an interactive desktop).
add_executable(moonsr_window_size_smoke main.cpp)
target_link_libraries(moonsr_window_size_smoke PRIVATE moonsr_capture moonsr_gpu user32)
