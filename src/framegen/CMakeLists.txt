# Owner: frame-generation-engineer (header contract frame_generator.h is owned by the lead)
add_library(moonsr_framegen STATIC
    frame_generator.cpp
    frame_generator.h
    motion_estimator.h
    matrix_refine.cpp
    matrix_refine.h
)
target_link_libraries(moonsr_framegen PUBLIC moonsr_gpu PRIVATE moonsr_shaders)
if(TARGET MoonSR_HardwareFlow)
    target_link_libraries(moonsr_framegen PRIVATE MoonSR_HardwareFlow)
    target_compile_definitions(moonsr_framegen PRIVATE MOONSR_EXPERIMENTAL_HARDWARE_FLOW=1)
endif()

# Matrix hardware backend (matrix_refine.h). Needs the Vulkan SDK's headers and glslc to build; nothing of it is linked or
# shipped (vulkan-1.dll comes with the graphics driver).
option(MOONSR_MATRIX_REFINE "Build the Vulkan matrix hardware backend of frame generation if the Vulkan SDK is present" ON)
if(MOONSR_MATRIX_REFINE)
    find_package(Vulkan QUIET COMPONENTS glslc)
endif()
if(MOONSR_MATRIX_REFINE AND Vulkan_INCLUDE_DIR AND Vulkan_GLSLC_EXECUTABLE AND Vulkan_VERSION VERSION_GREATER_EQUAL 1.3.290)
    set(spv_dir ${CMAKE_CURRENT_BINARY_DIR}/spv)
    file(MAKE_DIRECTORY ${spv_dir})
    set(comp ${CMAKE_SOURCE_DIR}/shaders/framegen/fg_refine_matrix.comp)
    set(spv_outputs "")
    foreach(tier 1 2)
        foreach(result float float16_t)
            set(out ${spv_dir}/fg_refine_matrix_${tier}_${result}.inc)
            # -O0: optimised specialization-constant expressions fail validation after specialization; the driver optimises.
            add_custom_command(
                OUTPUT ${out}
                COMMAND ${Vulkan_GLSLC_EXECUTABLE} --target-env=vulkan1.3 -O0 -Werror -mfmt=c -DTIER=${tier} -DRESULT=${result}
                        ${comp} -o ${out}
                DEPENDS ${comp}
                COMMENT "glslc fg_refine_matrix.comp tier ${tier} ${result}"
                VERBATIM)
            list(APPEND spv_outputs ${out})
        endforeach()
    endforeach()
    target_sources(moonsr_framegen PRIVATE ${spv_outputs})
    set_source_files_properties(matrix_refine.cpp PROPERTIES
        COMPILE_DEFINITIONS MOONSR_MATRIX_REFINE=1
        INCLUDE_DIRECTORIES "${Vulkan_INCLUDE_DIR};${spv_dir}"
        OBJECT_DEPENDS "${spv_outputs}")
    message(STATUS "Frame generation: matrix hardware backend enabled (Vulkan SDK ${Vulkan_VERSION})")
else()
    message(STATUS "Frame generation: matrix hardware backend NOT built (needs the Vulkan SDK 1.3.290 or newer with glslc)")
endif()
