# Owner: lead (contract); implementation by a development engineer
add_library(moonsr_diag STATIC
    frame_recorder.cpp
    hardware_video.h
    amf_recorder.cpp
    qsv_recorder.cpp
    frame_recorder.h
    mp4_writer.h
    nv_recorder.h
    lossless_movie.h
)
target_link_libraries(moonsr_diag PUBLIC moonsr_gpu PRIVATE windowscodecs ole32 mfplat mfreadwrite mfuuid)
# Static Windows dispatcher only. Intel's hardware runtime comes from the graphics driver.
set(vpl_root "${CMAKE_CURRENT_SOURCE_DIR}/third_party/vpl")
set(vpl_src "${vpl_root}/libvpl/src")
add_library(moonsr_vpl STATIC
    ${vpl_src}/windows/main.cpp
    ${vpl_src}/windows/mfx_critical_section.cpp
    ${vpl_src}/windows/mfx_dispatcher.cpp
    ${vpl_src}/windows/mfx_dispatcher_log.cpp
    ${vpl_src}/windows/mfx_driver_store_loader.cpp
    ${vpl_src}/windows/mfx_dxva2_device.cpp
    ${vpl_src}/windows/mfx_function_table.cpp
    ${vpl_src}/windows/mfx_library_iterator.cpp
    ${vpl_src}/windows/mfx_load_dll.cpp
    ${vpl_src}/windows/mfx_win_reg_key.cpp
    ${vpl_src}/mfx_dispatcher_vpl.cpp
    ${vpl_src}/mfx_dispatcher_vpl_loader.cpp
    ${vpl_src}/mfx_dispatcher_vpl_config.cpp
    ${vpl_src}/mfx_dispatcher_vpl_lowlatency.cpp
    ${vpl_src}/mfx_dispatcher_vpl_log.cpp
    ${vpl_src}/mfx_dispatcher_vpl_msdk.cpp
    ${vpl_src}/mfx_config_interface/mfx_config_interface.cpp
    ${vpl_src}/mfx_config_interface/mfx_config_interface_string_api.cpp)
target_compile_definitions(moonsr_vpl PRIVATE MFX_DEPRECATED_OFF MOONSR_VPL_DRIVER_STORE_ONLY)
target_include_directories(moonsr_vpl PRIVATE "${vpl_root}/libvpl")
target_include_directories(moonsr_vpl SYSTEM PUBLIC "${vpl_root}/api")
target_link_libraries(moonsr_vpl PRIVATE advapi32 cfgmgr32)
target_link_libraries(moonsr_diag PRIVATE moonsr_vpl)
target_compile_options(moonsr_vpl PRIVATE /UWIN32_LEAN_AND_MEAN /FIobjbase.h)
