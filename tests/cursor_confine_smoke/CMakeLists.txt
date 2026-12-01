# Owner: gpu-rendering-engineer. Console smoke test for cursor confinement (clips the real cursor; needs an interactive desktop).
add_executable(moonsr_cursor_confine_smoke main.cpp)
target_link_libraries(moonsr_cursor_confine_smoke PRIVATE moonsr_engine moonsr_cursor moonsr_gpu user32 ole32)
add_dependencies(moonsr_cursor_confine_smoke moonsr_testpattern)
