# SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

# SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

set(FIDELITYFX_INCLUDE_DIR ${CMAKE_SOURCE_DIR}/externals/FidelityFX-FSR/ffx-fsr)

set(FIDELITYFX_FILES
    ${FIDELITYFX_INCLUDE_DIR}/ffx_a.h
    ${FIDELITYFX_INCLUDE_DIR}/ffx_fsr1.h
)

set(GLSL_INCLUDES
    fidelityfx_fsr.frag
    ${FIDELITYFX_FILES}
)

set(SHADER_FILES
    vulkan_vertex_repack.comp
    astc_decoder.comp
    bc_encoder.comp
    blit_color_float.frag
    blit_color_srgb_to_linear.frag
    blit_color_square.frag
    block_linear_unswizzle_2d.comp
    vulkan_plain_unswizzle.comp
    blit_color_msaa.frag
    blit_depth.frag
    blit_depth_msaa.frag
    blit_depth_stencil_msaa.frag
    block_linear_unswizzle_3d.comp
    block_linear_unswizzle_3d_bcn.comp
    convert_abgr8_to_d24s8.frag
    convert_abgr8_to_d32f.frag
    convert_d32f_to_abgr8.frag
    convert_d24s8_to_abgr8.frag
    convert_depth_to_float.frag
    convert_float_to_depth.frag
    convert_msaa_to_non_msaa.comp
    convert_msaa_to_non_msaa.frag
    convert_msaa_to_non_msaa_depth.frag
    convert_msaa_to_non_msaa_depth_stencil.frag
    convert_non_msaa_to_msaa.comp
    convert_non_msaa_to_msaa.frag
    convert_non_msaa_to_msaa_depth.frag
    convert_non_msaa_to_msaa_depth_stencil.frag
    convert_s8d24_to_abgr8.frag
    full_screen_triangle.vert
    fxaa.frag
    fxaa.vert
    opengl_convert_s8d24.comp
    opengl_copy_bc4.comp
    opengl_fidelityfx_fsr.frag
    opengl_fidelityfx_fsr_easu.frag
    opengl_fidelityfx_fsr_rcas.frag
    opengl_lmem_warmup.comp
    opengl_present.frag
    opengl_present.vert
    opengl_present_scaleforce.frag
    opengl_smaa.glsl
    pitch_unswizzle.comp
    present_area.frag
    present_bicubic.frag
    present_zero_tangent.frag
    present_bspline.frag
    present_mitchell.frag
    present_gaussian.frag
    present_lanczos.frag
    present_spline1.frag
    present_mmpx.frag
    queries_prefix_scan_sum.comp
    queries_prefix_scan_sum_nosubgroups.comp
    resolve_conditional_render.comp
    smaa_edge_detection.vert
    smaa_edge_detection.frag
    smaa_blending_weight_calculation.vert
    smaa_blending_weight_calculation.frag
    smaa_neighborhood_blending.vert
    smaa_neighborhood_blending.frag
    temporal_sharpen.frag
    temporal_upscale.frag
    vulkan_blit_depth_stencil.frag
    vulkan_color_clear.frag
    vulkan_color_clear.vert
    vulkan_depthstencil_clear.frag
    vulkan_fidelityfx_fsr.vert
    vulkan_fidelityfx_fsr_easu_fp16.frag
    vulkan_fidelityfx_fsr_easu_fp32.frag
    vulkan_fidelityfx_fsr_rcas_fp16.frag
    vulkan_fidelityfx_fsr_rcas_fp32.frag
    vulkan_present.frag
    vulkan_present.vert
    vulkan_present_scaleforce_fp16.frag
    vulkan_present_scaleforce_fp32.frag
    vulkan_quad_indexed.comp
    vulkan_turbo_mode.comp
    vulkan_uint8.comp

    # Snapdragon Game Super Resolution
    sgsr1_shader.vert
    sgsr1_shader_mobile.frag
    sgsr1_shader_mobile_edge_direction.frag
    fsr3_optical_flow.comp
    fsr3_frame_interpolation.comp
    dlss_network_probe.comp
    camera_motion_vectors.comp
)

if (HAIKUOS)
    # glslangValidator WILL crash, glslang will not
    set(GLSLANGVALIDATOR "glslang")
else()
    # Normal sane platform who doesn't have a CRASHING glslangValidator
    find_program(GLSLANGVALIDATOR "glslangValidator")
endif()

if ("${GLSLANGVALIDATOR}" STREQUAL "GLSLANGVALIDATOR-NOTFOUND")
    message(FATAL_ERROR "Required program `glslangValidator` not found.")
endif()

set(GLSL_FLAGS "-DUseUniformBlock=1")
set(SPIR_V_VERSION "spirv1.3")
set(QUIET_FLAG "--quiet")

set(SHADER_INCLUDE ${CMAKE_CURRENT_BINARY_DIR}/include)
set(SHADER_DIR ${SHADER_INCLUDE}/video_core/host_shaders)
set(NX_HOST_SHADERS_INCLUDE "${SHADER_INCLUDE}" CACHE INTERNAL "Generated host shaders include directory")

set(INPUT_FILE ${CMAKE_CURRENT_SOURCE_DIR}/source_shader.h.in)
set(HEADER_GENERATOR ${CMAKE_CURRENT_SOURCE_DIR}/StringShaderHeader.cmake)

# Check if `--quiet` is available on host's glslangValidator version
# glslangValidator prints to STDERR iff an unrecognized flag is passed to it
execute_process(
    COMMAND
        ${GLSLANGVALIDATOR} ${QUIET_FLAG}
    ERROR_VARIABLE
        GLSLANG_ERROR
    # STDOUT variable defined to silence unnecessary output during CMake configuration
    OUTPUT_VARIABLE
        GLSLANG_OUTPUT
)

if (NOT GLSLANG_ERROR STREQUAL "")
    message(WARNING "Refusing to use unavailable flag `${QUIET_FLAG}` on `${GLSLANGVALIDATOR}`")
    set(QUIET_FLAG "")
endif()

function(add_string_shader_header out_list source_file)
    get_filename_component(filename "${source_file}" NAME)
    string(REPLACE "." "_" shader_name "${filename}")
    set(header_file "${SHADER_DIR}/${shader_name}.h")
    add_custom_command(
        OUTPUT
            "${header_file}"
        COMMAND
            ${CMAKE_COMMAND} -P "${HEADER_GENERATOR}" "${source_file}" "${header_file}" "${INPUT_FILE}"
        MAIN_DEPENDENCY
            "${source_file}"
        DEPENDS
            "${INPUT_FILE}"
            # HEADER_GENERATOR should be included here but msbuild seems to assume it's always modified
    )
    set(${out_list} ${${out_list}} "${header_file}" PARENT_SCOPE)
endfunction()

function(add_spirv_shader_header out_list source_file output_name)
    cmake_parse_arguments(ARG "" "" "FLAGS;DEPENDS" ${ARGN})

    string(TOUPPER "${output_name}_SPV" spirv_variable_name)
    set(spirv_header_file "${SHADER_DIR}/${output_name}_spv.h")
    add_custom_command(
        OUTPUT
            "${spirv_header_file}"
        COMMAND
            ${GLSLANGVALIDATOR} -V ${QUIET_FLAG} ${ARG_FLAGS}
            --variable-name ${spirv_variable_name} -o "${spirv_header_file}" "${source_file}"
            --target-env ${SPIR_V_VERSION}
        MAIN_DEPENDENCY
            "${source_file}"
        DEPENDS
            ${ARG_DEPENDS}
    )
    set(${out_list} ${${out_list}} "${spirv_header_file}" PARENT_SCOPE)
endfunction()

foreach(SOURCE_FILE IN ITEMS ${SHADER_FILES})
    set(ABS_SOURCE_FILE "${CMAKE_CURRENT_SOURCE_DIR}/${SOURCE_FILE}")
    get_filename_component(FILENAME "${ABS_SOURCE_FILE}" NAME)
    string(REPLACE "." "_" SHADER_NAME "${FILENAME}")
    # Skip generating source headers on Vulkan exclusive files
    if (NOT ${FILENAME} MATCHES "vulkan.*")
        add_string_shader_header(SHADER_HEADERS "${ABS_SOURCE_FILE}")
    endif()
    # Skip compiling to SPIR-V OpenGL exclusive files
    if (NOT ${FILENAME} MATCHES "opengl.*")
        add_spirv_shader_header(SHADER_HEADERS "${ABS_SOURCE_FILE}" "${SHADER_NAME}"
            FLAGS -I"${FIDELITYFX_INCLUDE_DIR}" ${GLSL_FLAGS}
        )
    endif()
endforeach()

# Integer variants of the MSAA conversion shaders. They only differ from the float
# source in the sampler and output types, so they are generated from it via defines.
set(SHADER_TYPE_VARIANTS
    "convert_msaa_to_non_msaa.frag|sint|isampler2DMS|ivec4"
    "convert_msaa_to_non_msaa.frag|uint|usampler2DMS|uvec4"
    "convert_non_msaa_to_msaa.frag|sint|isampler2D|ivec4"
    "convert_non_msaa_to_msaa.frag|uint|usampler2D|uvec4"
)

foreach(VARIANT IN ITEMS ${SHADER_TYPE_VARIANTS})
    string(REPLACE "|" ";" VARIANT_PARTS ${VARIANT})
    list(GET VARIANT_PARTS 0 VARIANT_FILENAME)
    list(GET VARIANT_PARTS 1 VARIANT_SUFFIX)
    list(GET VARIANT_PARTS 2 VARIANT_SAMPLER)
    list(GET VARIANT_PARTS 3 VARIANT_TEXEL)

    set(VARIANT_SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/${VARIANT_FILENAME})
    get_filename_component(VARIANT_STEM ${VARIANT_FILENAME} NAME_WE)
    get_filename_component(VARIANT_EXT ${VARIANT_FILENAME} EXT)
    string(REPLACE "." "" VARIANT_EXT ${VARIANT_EXT})
    set(VARIANT_NAME ${VARIANT_STEM}_${VARIANT_SUFFIX}_${VARIANT_EXT})

    add_spirv_shader_header(SHADER_HEADERS "${VARIANT_SOURCE}" "${VARIANT_NAME}"
        FLAGS
            -I"${FIDELITYFX_INCLUDE_DIR}"
            ${GLSL_FLAGS}
            -DSAMPLER_TYPE=${VARIANT_SAMPLER}
            -DTEXEL_TYPE=${VARIANT_TEXEL}
    )
endforeach()

# AMD FidelityFX Super Resolution 3.1 upscaler (externals/FidelityFX-SDK, unmodified): the SDK's
# Vulkan pass files, compiled with one set of options (render-size motion vectors, reversed depth,
# HDR colour, reference Lanczos), plus the sharpening and the no-wave-operation SPD variants.
set(FSR3_GPU_DIR ${CMAKE_SOURCE_DIR}/externals/FidelityFX-SDK/include/FidelityFX/gpu)
set(FSR3_PASS_DIR ${CMAKE_SOURCE_DIR}/externals/FidelityFX-SDK/shaders/fsr3upscaler)
file(GLOB FSR3_GPU_FILES ${FSR3_GPU_DIR}/*.h ${FSR3_GPU_DIR}/fsr1/*.h ${FSR3_GPU_DIR}/spd/*.h
     ${FSR3_GPU_DIR}/fsr3upscaler/*.h)
set(FSR3_FLAGS
    -DFFX_GPU=1
    -DFFX_GLSL=1
    -DFFX_FSR3UPSCALER_OPTION_UPSAMPLE_SAMPLERS_USE_DATA_HALF=0
    -DFFX_FSR3UPSCALER_OPTION_ACCUMULATE_SAMPLERS_USE_DATA_HALF=0
    -DFFX_FSR3UPSCALER_OPTION_REPROJECT_SAMPLERS_USE_DATA_HALF=1
    -DFFX_FSR3UPSCALER_OPTION_POSTPROCESSLOCKSTATUS_SAMPLERS_USE_DATA_HALF=0
    -DFFX_FSR3UPSCALER_OPTION_UPSAMPLE_USE_LANCZOS_TYPE=2
    -DFFX_FSR3UPSCALER_OPTION_REPROJECT_USE_LANCZOS_TYPE=0
    -DFFX_FSR3UPSCALER_OPTION_HDR_COLOR_INPUT=1
    -DFFX_FSR3UPSCALER_OPTION_LOW_RESOLUTION_MOTION_VECTORS=1
    -DFFX_FSR3UPSCALER_OPTION_JITTERED_MOTION_VECTORS=0
    -DFFX_FSR3UPSCALER_OPTION_INVERTED_DEPTH=1
)
set(FSR3_VARIANTS
    "prepare_inputs|prepare_inputs|none"
    "luma_pyramid|luma_pyramid|none"
    "luma_pyramid_nowave|luma_pyramid|-DFFX_SPD_NO_WAVE_OPERATIONS=1"
    "shading_change_pyramid|shading_change_pyramid|none"
    "shading_change_pyramid_nowave|shading_change_pyramid|-DFFX_SPD_NO_WAVE_OPERATIONS=1"
    "shading_change|shading_change|none"
    "prepare_reactivity|prepare_reactivity|none"
    "luma_instability|luma_instability|none"
    "accumulate|accumulate|none"
    "accumulate_sharpen|accumulate|-DFFX_FSR3UPSCALER_OPTION_APPLY_SHARPENING=1"
    "rcas|rcas|none"
)

foreach(VARIANT IN ITEMS ${FSR3_VARIANTS})
    string(REPLACE "|" ";" VARIANT_PARTS "${VARIANT}")
    list(GET VARIANT_PARTS 0 FSR3_NAME)
    list(GET VARIANT_PARTS 1 FSR3_PASS)
    list(GET VARIANT_PARTS 2 FSR3_DEFINE)
    if (FSR3_DEFINE STREQUAL "none")
        set(FSR3_DEFINE "")
    endif()
    if (NOT FSR3_DEFINE MATCHES "APPLY_SHARPENING")
        list(APPEND FSR3_DEFINE -DFFX_FSR3UPSCALER_OPTION_APPLY_SHARPENING=0)
    endif()
    set(FSR3_SOURCE ${FSR3_PASS_DIR}/ffx_fsr3upscaler_${FSR3_PASS}_pass.glsl)
    add_spirv_shader_header(SHADER_HEADERS "${FSR3_SOURCE}" "fsr3_upscaler_${FSR3_NAME}_comp"
        FLAGS
            -S comp
            -I"${FSR3_GPU_DIR}"
            -I"${FSR3_GPU_DIR}/fsr3upscaler"
            ${FSR3_FLAGS}
            ${FSR3_DEFINE}
        DEPENDS ${FSR3_GPU_FILES}
    )
endforeach()

foreach(FILEPATH IN ITEMS ${FIDELITYFX_FILES})
    add_string_shader_header(SHADER_HEADERS "${FILEPATH}")
endforeach()

set(SHADER_SOURCES ${SHADER_FILES})
list(APPEND SHADER_SOURCES ${GLSL_INCLUDES})

add_custom_target(host_shaders
    DEPENDS
        ${SHADER_HEADERS}
    SOURCES
        ${SHADER_SOURCES}
)
