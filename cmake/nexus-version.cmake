get_filename_component(nexus_temporal_root "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
if(NOT TARGET nexus_temporal)
  add_subdirectory("${nexus_temporal_root}/temporal" "${CMAKE_BINARY_DIR}/NR-Nexus")
endif()
# Use with -DCMAKE_PROJECT_renodx_INCLUDE=<this file> in RenoDX's existing build.
# Defer until its dlss5 target exists; no upstream CMake files are modified.
function(nr_nexus_apply_version)
  get_filename_component(nexus_root "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/.." ABSOLUTE)
  file(READ "${nexus_root}/version.h" nexus_header)
  if(NOT nexus_header MATCHES "#define NR_NEXUS_VERSION \"([^\"]+)\"")
    message(FATAL_ERROR "Missing NR_NEXUS_VERSION in version.h")
  endif()
  set(nexus_version "${CMAKE_MATCH_1}")
  if(NOT nexus_version MATCHES "^([0-9]+)[.]([0-9]+)[.]([0-9]+)(-[0-9A-Za-z.-]+)?([+][0-9A-Za-z.-]+)?$")
    message(FATAL_ERROR "Invalid NR Nexus SemVer: ${nexus_version}")
  endif()
  set(nexus_major "${CMAKE_MATCH_1}")
  set(nexus_minor "${CMAKE_MATCH_2}")
  set(nexus_patch "${CMAKE_MATCH_3}")
  if(NOT TARGET dlss5)
    message(FATAL_ERROR "The dlss5 target in RenoDX is required")
  endif()
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${nexus_root}/version.h")
  # Replace only this target's generated version resource; the host stays intact.
  get_target_property(nexus_sources dlss5 SOURCES)
  list(FILTER nexus_sources EXCLUDE REGEX "[/\\\\]resource[.]rc$")
  set_property(TARGET dlss5 PROPERTY SOURCES "${nexus_sources}")
  target_sources(dlss5 PRIVATE "${nexus_root}/cmake/nexus-version.rc")
  target_include_directories(dlss5 SYSTEM PRIVATE
    "${nexus_root}/.local/temporal/intel-xess-v3.0.2/inc"
    "${nexus_root}/.local/vulkan-headers/Vulkan-Headers-2cd90f9d20df57eac214c148f3aed885372ddcfe/include")
  option(NR_NEXUS_IME_DIAGNOSTICS "Enable the synthetic, opt-in IME research overlay" OFF)
  if(NR_NEXUS_IME_DIAGNOSTICS)
    target_compile_definitions(dlss5 PRIVATE NR_NEXUS_IME_DIAGNOSTICS)
  endif()
  option(NR_NEXUS_DEV_CONTROL "Enable the local development-only configuration pipe" OFF)
  if(NR_NEXUS_DEV_CONTROL)
    target_compile_definitions(dlss5 PRIVATE NR_NEXUS_DEV_CONTROL)
  endif()
  target_compile_definitions(dlss5 PRIVATE
    "VER_FILEVERSION=${nexus_major},${nexus_minor},${nexus_patch},0"
    "VER_FILEVERSION_STR=\"${nexus_version}\\0\""
    "$<$<CONFIG:Debug>:RENODX_DLSS5_DEBUG>")
  # The SDK and the add-on must share the process-gate implementation for NGX.
  # Static libraries are build inputs only. No NVIDIA SR runtime is copied here.
  set(nexus_ngx_lib "${nexus_root}/.local/temporal/nvidia-ngx-a291cc7/lib/Windows_x86_64/x64")
  target_link_libraries(dlss5 PRIVATE d3d12 d3dcompiler dxgi mfuuid
    debug "${nexus_ngx_lib}/nvsdk_ngx_s_dbg.lib"
    optimized "${nexus_ngx_lib}/nvsdk_ngx_s.lib")
  # The ordinary HLSL embed builds DXIL. Use the same locked SPIR-V bytecode
  # that exercises the native Vulkan image and feature contract.
  set(nexus_dlaa_vk_dir "${CMAKE_CURRENT_BINARY_DIR}/nexus-dlaa-vulkan")
  target_include_directories(dlss5 PRIVATE "${nexus_dlaa_vk_dir}")
  foreach(entry IN ITEMS "prepare:cs_6_2" "pixel:ps_6_2" "vertex:vs_6_2")
    string(REPLACE ":" ";" fields "${entry}")
    list(GET fields 0 stage)
    list(GET fields 1 profile)
    set(shader "${nexus_root}/shaders/temporal_native_dlaa_vulkan_${stage}.${profile}.hlsl")
    set(bytecode "${nexus_dlaa_vk_dir}/nexus_dlaa_vk_${stage}.spv")
    set(header "${nexus_dlaa_vk_dir}/nexus_dlaa_vk_${stage}.h")
    add_custom_command(OUTPUT "${header}" "${bytecode}"
      COMMAND "${CMAKE_COMMAND}" -E make_directory "${nexus_dlaa_vk_dir}"
      COMMAND "${DXC_BIN}" -spirv -fspv-target-env=vulkan1.1 -T "${profile}" -E main -WX -O3
        -I "${nexus_root}/shaders" -fvk-t-shift 0 0 -fvk-u-shift 3 0 -fvk-b-shift 6 0
        -Fo "${bytecode}" "${shader}"
      COMMAND $<TARGET_FILE:embed_file> "${bytecode}" "${header}"
      DEPENDS "${shader}" "${DXC_BIN}" embed_file
        "${nexus_root}/shaders/temporal_native_dlaa_pixel.ps_5_0.hlsl"
        "${nexus_root}/shaders/temporal_native_dlaa_vertex.vs_5_0.hlsl"
        "${nexus_root}/shaders/temporal_native_dlaa_transfer.hlsli"
      VERBATIM)
    target_sources(dlss5 PRIVATE "${header}")
  endforeach()
  add_dependencies(nexus_temporal dlss5-shaders)
  target_include_directories(nexus_temporal PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/dlss5.include/embed")
  add_dependencies(dlss5 nexus_temporal)
  add_custom_command(TARGET dlss5 POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:dlss5>/NR-Nexus"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
      "$<TARGET_FILE:nexus_temporal>"
      "${nexus_root}/.local/temporal/fidelityfx-v1.1.4/sdk/libs/pix/bin/x64/WinPixEventRuntime.dll"
      "${nexus_root}/.local/temporal/msvc-crt-x64/msvcp140.dll"
      "${nexus_root}/.local/temporal/msvc-crt-x64/msvcp140_1.dll"
      "${nexus_root}/.local/temporal/msvc-crt-x64/vcruntime140.dll"
      "${nexus_root}/.local/temporal/msvc-crt-x64/vcruntime140_1.dll"
      "${nexus_root}/.local/temporal/intel-xess-v3.0.2/bin/libxess_fg.dll"
      "${nexus_root}/.local/temporal/intel-xess-v3.0.2/bin/libxell.dll"
      "${nexus_root}/.local/temporal/nvidia-dlss-sr-v310.9.16/lib/Windows_x86_64/rel/nvngx_dlss.dll"
      "$<TARGET_FILE_DIR:dlss5>/NR-Nexus/"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
      "${nexus_root}/.local/temporal/fidelityfx-v1.1.4/PrebuiltSignedDLL/amd_fidelityfx_dx12.dll"
      "$<TARGET_FILE_DIR:dlss5>/NR-Nexus/nexus-ffx-dx12.dll")
  message(STATUS "NR Nexus: v${nexus_version}; loader: renodx-dlss5.addon64")
endfunction()

cmake_language(DEFER CALL nr_nexus_apply_version)
