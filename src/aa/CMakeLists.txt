# Owner: upscaling-engineer (algorithms), shader-engineer (HLSL under shaders/aa/). Contract header aa_pass.h: lead.
# Pattern-based morphological anti-aliasing with directional coverage and optional temporal history.
add_library(moonsr_aa STATIC
    aa_pass.cpp
    aa_pass.h
)
target_link_libraries(moonsr_aa PUBLIC moonsr_gpu PRIVATE moonsr_shaders)
