# MM3's authored shaders (distance fog, end-of-scene pass). The runtime owns no copy of these rules or HLSL.
# _mm3_shader(target generated-dir source entry): <entry>.<format>.h with the bytes of <entry>_<format>.
function(_mm3_shader target gen shader entry)
    string(REGEX MATCH "vs$|ps$" stage "${entry}")
    string(TOUPPER "${stage}" STAGE)
    set(formats spirv)
    if(WIN32)
        list(APPEND formats dxil)
    endif()
    foreach(format IN LISTS formats)
        set(out "${gen}/mm3_${entry}.${format}.h")
        set(flags)
        if(format STREQUAL "spirv")
            set(flags -spirv -fspv-target-env=vulkan1.0 -fvk-use-dx-layout)
        endif()
        add_custom_command(OUTPUT "${out}"
            COMMAND "${XBOXRECOMP_DXC}" -nologo -HV 2018 -Wno-ignored-attributes
                -T ${stage}_6_0 -E ${entry} -D SDLGPU -D STAGE_${STAGE}
                -I "${XBOXRECOMP_DIR}/src/video/shaders" ${flags}
                -Fh "${out}" -Vn mm3_${entry}_${format} "${shader}"
            DEPENDS "${shader}" "${XBOXRECOMP_DIR}/src/video/shaders/nv2a_bindings.hlsli"
            VERBATIM)
        target_sources(${target} PRIVATE "${out}")
    endforeach()
endfunction()

function(mm3_render_fog_shaders target)
    get_filename_component(_shaders "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../src/mods/shaders" ABSOLUTE)
    set(_gen "${CMAKE_CURRENT_BINARY_DIR}/${target}_mm3_fog")
    file(MAKE_DIRECTORY "${_gen}")
    target_include_directories(${target} PRIVATE "${_gen}")
    foreach(_entry fog_vs fog_ps)
        _mm3_shader(${target} "${_gen}" "${_shaders}/distance_fog.hlsl" ${_entry})
    endforeach()
    foreach(_entry post_vs light_ps blur_ps shafts_ps down_ps up_ps compose_ps aa_ps)
        _mm3_shader(${target} "${_gen}" "${_shaders}/scene_post.hlsl" ${_entry})
    endforeach()
endfunction()
