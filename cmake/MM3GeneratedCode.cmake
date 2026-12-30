# MM3 generated-function ownership, wrappers and strict call-site seams.
# Call from the game source directory; source properties belong to that directory.
function(mm3_prepare_generated_sources out RECOMP_GEN_DIR)
    file(GLOB RECOMP_GEN_SOURCES CONFIGURE_DEPENDS
        "${RECOMP_GEN_DIR}/*.c")
    # Setup reuses generated functions on an existing checkout. Refresh the
    # project's compatibility header so pulling fixes does not require regeneration.
    configure_file("${CMAKE_CURRENT_SOURCE_DIR}/src/mm3_recomp_types.h"
        "${RECOMP_GEN_DIR}/recomp_types.h" COPYONLY)
    configure_file("${CMAKE_CURRENT_SOURCE_DIR}/tools/xboxrecomp/templates/runtime/recomp_types.h"
        "${RECOMP_GEN_DIR}/recomp_base.h" COPYONLY)

    # Generated functions move between split chunks whenever the generator's
    # function list changes, so find each project hook's owner instead of naming
    # a chunk. Hooks rename the generated definition to <name>_original and the
    # project supplies <name>.
    set(MM3_RENAMED_FUNCTIONS
        sub_00170E5D sub_000145DC sub_001F02AD
        sub_0025968E                 # widescreen: wraps the projection-matrix builder
        sub_001DB6E8 sub_001F2A71 sub_001F443D  # skip intro: movie play, frame, skip check
    )
    if(MM3_MOVIE_INPUT_TRACE)
        list(APPEND MM3_RENAMED_FUNCTIONS sub_0035BDC0)
    endif()
    if(MM3_FRONTEND_WATCH)
        list(APPEND MM3_RENAMED_FUNCTIONS sub_000FA37E sub_0011935B sub_001253F4 sub_0008E420 sub_0008E3C0)
        set_property(SOURCE "src/recomp_manual.c" APPEND PROPERTY
            COMPILE_DEFINITIONS "MM3_HEAP_WATCH_WRAPPER=1")
    endif()
    # Render distance renames definitions only: renaming every reference with a
    # compile definition would bypass the hooks for callers in the same chunk.
    set(MM3_DISTANCE_FUNCTIONS sub_000D9E2E sub_000E2D5B sub_000F4AC3 sub_000FE71E
        sub_001630A7 sub_001661D0 sub_0020FB2E sub_002256C7 sub_00248518 sub_002203E5 sub_0022F298 sub_0015A929 sub_00159186 sub_000F8DCE sub_000F8750
        sub_000F3F93 sub_0022888A)
    set(MM3_DEFINITION_ONLY_FUNCTIONS ${MM3_DISTANCE_FUNCTIONS})
    # In-memory mission script correction and old-film filter lifecycle reset.
    list(APPEND MM3_DEFINITION_ONLY_FUNCTIONS sub_00088A6E sub_00235D1C sub_00237392)
    # Availability queries and career menu state; never alter profile unlock keys.
    list(APPEND MM3_DEFINITION_ONLY_FUNCTIONS sub_001E50A9 sub_001E5E9D sub_0012530C sub_001218F7 sub_001238B7)
    list(APPEND MM3_DEFINITION_ONLY_FUNCTIONS sub_00235F5B sub_00235EB6)
    # Native menu layout, focus, activation and composite control geometry.
    list(APPEND MM3_DEFINITION_ONLY_FUNCTIONS sub_001C5935 sub_000C2FA7 sub_00246894
        sub_001118C7 sub_00111CBF sub_001C1585 sub_00103E41 sub_00103FBD sub_001038D0
        sub_0010DDC0 sub_001C44F8 sub_00117B03 sub_00117C99 sub_00117D11
        sub_00104F7B sub_0010514E sub_0010553A)
    # The main loop and world update can share a generated chunk. Rename only
    # these definitions so direct and same-chunk calls enter the clocked wrappers.
    set(MM3_SIMULATION_FUNCTIONS sub_00025422 sub_0002545A sub_001E7590 sub_001EC8E6
        sub_0022DBBF sub_001E6C87)   # AI instrumentation
    list(APPEND MM3_DEFINITION_ONLY_FUNCTIONS ${MM3_SIMULATION_FUNCTIONS})
    # Building diagnostics keep same-chunk calls routed through opt-in wrappers.
    set(MM3_BUILDING_FUNCTIONS sub_00168A77 sub_001C7B15 sub_001A67BA sub_00166E01
        sub_001681FB sub_00167DA5 sub_00166B3E sub_00162F75)
    list(APPEND MM3_DEFINITION_ONLY_FUNCTIONS ${MM3_BUILDING_FUNCTIONS})
    # Retire struck tree collisions and animate their native models while falling.
    list(APPEND MM3_DEFINITION_ONLY_FUNCTIONS sub_0016AEDB sub_000E1F49 sub_001D137B)
    # Preserve same-chunk near-camera calls to the chase-distance adjustment.
    list(APPEND MM3_DEFINITION_ONLY_FUNCTIONS sub_001EEC53)
    # Widescreen: the race's menus, for whether players are being waited for.
    list(APPEND MM3_DEFINITION_ONLY_FUNCTIONS sub_001272F4)
    # Cache map texture ownership at native load/reconfiguration/destruction boundaries.
    list(APPEND MM3_DEFINITION_ONLY_FUNCTIONS sub_0011C742 sub_0011CAAC sub_0007CEC3)
    # Preserve same-chunk locale calls to the custom vehicle-name extension.
    list(APPEND MM3_DEFINITION_ONLY_FUNCTIONS sub_0011C194)
    # Preserve same-chunk catalog calls to the retired-car selection fallback.
    list(APPEND MM3_DEFINITION_ONLY_FUNCTIONS sub_001DDFC5)
    # The saved language (and its voices): menu base constructor and updateLanguage.
    list(APPEND MM3_DEFINITION_ONLY_FUNCTIONS sub_001193A6 sub_00124822)
    # Split screen with more than two players: camera start, controllers, hidden buildings, HUD.
    list(APPEND MM3_DEFINITION_ONLY_FUNCTIONS sub_001E44B6 sub_001F3163 sub_001A6CE3 sub_001A6875 sub_0011FE40
        sub_00069807 sub_00120855 sub_001F34F7 sub_000C5D0D sub_00102106 sub_0011C368
        sub_001155DD sub_00115015 sub_00115B9E sub_00114DA0
        sub_000DEA67 sub_000DE5BC sub_000DE5A8 sub_000DFE41)
    # The hot visibility leaf keeps its balanced x87 scratch stack in native locals.
    list(APPEND MM3_DEFINITION_ONLY_FUNCTIONS sub_001C793A)
    # Gameplay mods: timer create and bonus (time limits), race AI update, car damage step.
    list(APPEND MM3_DEFINITION_ONLY_FUNCTIONS sub_001F5F24 sub_001F5A5A sub_0014194C sub_001CDB6C
        sub_0016FC89 sub_001EA16C   # hold the race: engine timer counter, race camera matrix
        sub_000CF2DA                # car lamps: one lamp node of a car
        sub_00019ED1)               # full-detail cars: the string insert that adds "_lod1"
    # Playing sounds (src/mm3_sound_list.c): destructor, removal through the handle, the frame's walk;
    # the last free buffer for a sound in the world.
    list(APPEND MM3_DEFINITION_ONLY_FUNCTIONS sub_000CC242 sub_000CE547 sub_000CE60F sub_00079626)
    # Street props (src/mm3_prop_budget.c): model queue allocator, the city renderer's draw.
    list(APPEND MM3_DEFINITION_ONLY_FUNCTIONS sub_00168BDD sub_0016A476)
    # Building walls (src/mm3_wall_queue.c): the allocators of a pass's tables, and their draw.
    list(APPEND MM3_DEFINITION_ONLY_FUNCTIONS sub_00162DE7 sub_00162E6D sub_00162EBA sub_00162EF3 sub_00163481)
    # Opponents never finish: race start, the script run that checkpoint reports end in.
    list(APPEND MM3_DEFINITION_ONLY_FUNCTIONS sub_001F937C sub_00214F74)
    # The first XAPI worker's entry: main.c wraps it to register the main worker thread.
    list(APPEND MM3_DEFINITION_ONLY_FUNCTIONS sub_00083A6C)
    # Factory profiles bind the real constructed controller and leave retail cars
    # on their original torque and gearbox paths, including same-chunk calls.
    list(APPEND MM3_DEFINITION_ONLY_FUNCTIONS sub_0021ED64 sub_001D0E2D sub_001CB7E8 sub_001CB881 sub_001CB9A5 sub_001CF7B4)
    # Xbox Live between linked players: the XOnline library's entry points, and the
    # two menu actions that leave for the dashboard and the downloader.
    list(APPEND MM3_DEFINITION_ONLY_FUNCTIONS
        sub_00296220 sub_0029622B sub_00296236 sub_00296241 sub_00296250 sub_0029625B sub_00296266
        sub_0029627C sub_00296287 sub_00296296 sub_002962C6 sub_002962D1 sub_002962EF sub_0029630D
        sub_0029631C sub_00296327 sub_00296332 sub_0029633D sub_00296348 sub_0029636C sub_00296377
        sub_00296382 sub_0029638D sub_00296398 sub_002963A3 sub_002963AE sub_002963B9 sub_002963DB
        sub_002963FC sub_0029641D sub_00296428 sub_00296433 sub_0029643E sub_0029644D sub_00296458
        sub_0029647A sub_0029649C sub_002967CF sub_002968BA sub_00182CCB sub_00229D00
        sub_0010E52D                # the sign-in screen, without New Account
        sub_001C37E4                # menu files, without the entries that do nothing
        sub_001C38DA
        sub_0023DEB7                # A on a player's row
        sub_0010B20D                # the PLAYERS options of a linked game
        sub_0010AAFE                # likewise, a press on one
        sub_001216FC sub_00124270 sub_001217A5   # its System Link names
        sub_001F734A sub_001F735E   # numbers a joiner is told
        sub_00088ADE                # says what stopped a race script
        sub_00241E8F                # the players after a race, when too many to fit
        sub_0020894C                # a race's black screen waits for its city
        sub_001093BB                # the names over cars, likewise
        sub_002414D8                # a player's colour
        sub_002B2320                # how many consoles the network library can reach
        sub_00184593                # a race starts: cars for a test's stand-ins
        sub_00200ACC                # shows a player a message: not a stand-in
        sub_00202777)               # its player numbers; stand-ins of a test (MM3_TEST_PLAYERS)
    if(MM3_UNLOCK_ALL_CARS)
        list(APPEND MM3_DEFINITION_ONLY_FUNCTIONS sub_001DEA30)
    endif()

    list(JOIN MM3_RENAMED_FUNCTIONS "|" hook_names)
    list(JOIN MM3_DEFINITION_ONLY_FUNCTIONS "|" distance_names)
    set(MM3_SEAM_FUNCTIONS sub_00344900 sub_003449B0 sub_0013FE96 sub_0014E808)
    include("${CMAKE_CURRENT_SOURCE_DIR}/scripts/mm3_dma_publish_seam.cmake")
    include("${CMAKE_CURRENT_SOURCE_DIR}/scripts/mm3_collision_call_seam.cmake")
    list(APPEND MM3_SEAM_FUNCTIONS sub_0023F09B)
    include("${CMAKE_CURRENT_SOURCE_DIR}/scripts/mm3_speedometer_seam.cmake")
    list(APPEND MM3_SEAM_FUNCTIONS sub_0011CA25 sub_0011D1E8 sub_0011D808 sub_0011CAE8)
    include("${CMAKE_CURRENT_SOURCE_DIR}/scripts/mm3_map_zoom_seam.cmake")
    list(APPEND MM3_SEAM_FUNCTIONS sub_00201BCA sub_0011CAE8 sub_00120091 sub_00116535 sub_0014BAE9 sub_0014C121)
    list(REMOVE_DUPLICATES MM3_SEAM_FUNCTIONS)
    include("${CMAKE_CURRENT_SOURCE_DIR}/scripts/mm3_race_guidance_seam.cmake")
    include("${CMAKE_CURRENT_SOURCE_DIR}/scripts/mm3_tree_contact_seam.cmake")
    list(APPEND MM3_SEAM_FUNCTIONS sub_0015BF5A sub_0015D2DD)
    include("${CMAKE_CURRENT_SOURCE_DIR}/scripts/mm3_player_bits_seam.cmake")
    list(APPEND MM3_SEAM_FUNCTIONS ${MM3_PLAYER_BITS_FUNCTIONS})
    include("${CMAKE_CURRENT_SOURCE_DIR}/scripts/mm3_contact_pairs_seam.cmake")
    list(APPEND MM3_SEAM_FUNCTIONS sub_0012AC20)
    include("${CMAKE_CURRENT_SOURCE_DIR}/scripts/mm3_early_car_seam.cmake")
    list(APPEND MM3_SEAM_FUNCTIONS sub_0018036E)
    include("${CMAKE_CURRENT_SOURCE_DIR}/scripts/mm3_city_blocks_seam.cmake")
    list(APPEND MM3_SEAM_FUNCTIONS sub_0016F53C sub_0022D805)
    include("${CMAKE_CURRENT_SOURCE_DIR}/scripts/mm3_split_screen_seam.cmake")
    list(APPEND MM3_SEAM_FUNCTIONS ${MM3_SPLIT_FUNCTIONS})
    list(REMOVE_DUPLICATES MM3_SEAM_FUNCTIONS)
    include("${CMAKE_CURRENT_SOURCE_DIR}/scripts/mm3_voice_seats_seam.cmake")
    list(APPEND MM3_SEAM_FUNCTIONS sub_00195F91)
    include("${CMAKE_CURRENT_SOURCE_DIR}/scripts/mm3_dsound_isr_seam.cmake")
    list(APPEND MM3_SEAM_FUNCTIONS ${MM3_DSOUND_GUARD_FUNCTIONS})
    if(MM3_NATIVE_FENCE_WAIT)
        list(APPEND MM3_SEAM_FUNCTIONS sub_00344640)
        include("${CMAKE_CURRENT_SOURCE_DIR}/scripts/mm3_fence_wait_seam.cmake")
    endif()
    list(JOIN MM3_SEAM_FUNCTIONS "|" seam_names)
    # recomp_runtime_entries.c holds the project's replacement x87 helper bodies.
    set(hook_scan_sources ${RECOMP_GEN_SOURCES})
    list(FILTER hook_scan_sources EXCLUDE REGEX "/recomp_runtime_entries[.]c$")
    foreach(generated_source IN LISTS hook_scan_sources)
        file(STRINGS "${generated_source}" hooked_definitions
            REGEX "^void (${hook_names}|${distance_names}|${seam_names})[(]void[)]$")
        foreach(definition IN LISTS hooked_definitions)
            string(REGEX REPLACE "^void (sub_[0-9A-F]+)[(]void[)]$" "\\1" hooked "${definition}")
            if(DEFINED owner_${hooked})
                message(FATAL_ERROR "${hooked} is defined in ${owner_${hooked}} and ${generated_source}")
            endif()
            set(owner_${hooked} "${generated_source}")
        endforeach()
    endforeach()
    foreach(hooked IN LISTS MM3_RENAMED_FUNCTIONS MM3_DEFINITION_ONLY_FUNCTIONS MM3_SEAM_FUNCTIONS)
        if(NOT DEFINED owner_${hooked})
            message(FATAL_ERROR "No generated definition of ${hooked} in ${RECOMP_GEN_DIR}")
        endif()
    endforeach()
    if(MM3_FRONTEND_WATCH)
        if(MSVC)
            set(watch_include "/FI${CMAKE_CURRENT_SOURCE_DIR}/src/mm3_frontend_watch_hook.h")
        else()
            set(watch_include "-include" "${CMAKE_CURRENT_SOURCE_DIR}/src/mm3_frontend_watch_hook.h")
        endif()
        set_property(SOURCE ${RECOMP_GEN_SOURCES} APPEND PROPERTY COMPILE_OPTIONS ${watch_include})
    endif()

    # 0x252AF and the runtime-proven entries are supplied by the project. The
    # generator also lists them in the aggregate unresolved-stub TU; rename those
    # fallbacks so the real definitions own the dispatch symbols.
    set(RECOMP_UNRESOLVED_STUB "${RECOMP_GEN_DIR}/recomp_stubs_unresolved.c")
    set_property(SOURCE "${RECOMP_UNRESOLVED_STUB}" APPEND PROPERTY
        COMPILE_DEFINITIONS "sub_000252AF=sub_000252AF_unresolved")
    # Stop at the first stub that runs (recomp_unresolved_stub_stop in xboxrecomp).
    set_property(SOURCE "${RECOMP_UNRESOLVED_STUB}" APPEND PROPERTY
        COMPILE_DEFINITIONS "RECOMP_UNRESOLVED_STUB_OBSERVE=recomp_unresolved_stub_stop")
    # Prototypes those two generated files use without declaring (see the header).
    if(MSVC)
        set(mm3_gen_prototypes "/FI${CMAKE_CURRENT_SOURCE_DIR}/src/mm3_gen_prototypes.h")
    else()
        set(mm3_gen_prototypes "-include" "${CMAKE_CURRENT_SOURCE_DIR}/src/mm3_gen_prototypes.h")
    endif()
    set_property(SOURCE "${RECOMP_UNRESOLVED_STUB}" "${RECOMP_GEN_DIR}/recomp_runtime_entries.c"
        APPEND PROPERTY COMPILE_OPTIONS ${mm3_gen_prototypes})
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/mm3_runtime_entry_repairs.json")
    file(READ "${CMAKE_CURRENT_SOURCE_DIR}/mm3_runtime_entry_repairs.json" runtime_entries_json)
    string(JSON runtime_entry_count LENGTH "${runtime_entries_json}")
    math(EXPR runtime_entry_last "${runtime_entry_count} - 1")
    foreach(runtime_entry_index RANGE 0 ${runtime_entry_last})
        string(JSON runtime_entry_start GET "${runtime_entries_json}" ${runtime_entry_index} start)
        string(SUBSTRING "${runtime_entry_start}" 2 8 runtime_entry_suffix)
        set_property(SOURCE "${RECOMP_UNRESOLVED_STUB}" APPEND PROPERTY
            COMPILE_DEFINITIONS "sub_${runtime_entry_suffix}=sub_${runtime_entry_suffix}_unresolved")
    endforeach()

    # All wrappers rename only their generated definitions. A compile definition
    # also renames same-chunk calls, bypassing the wrapper (including the world
    # scheduler). Preserve the fork's loop seams and other source properties in
    # one transformed copy per owning chunk.
    set(chunk_hooks ${MM3_RENAMED_FUNCTIONS} ${MM3_DEFINITION_ONLY_FUNCTIONS})
    set(distance_owners "")
    foreach(hooked IN LISTS chunk_hooks MM3_SEAM_FUNCTIONS)
        list(APPEND distance_owners "${owner_${hooked}}")
    endforeach()
    list(REMOVE_DUPLICATES distance_owners)
    # Regeneration must refresh every transformed copy, including definition-only
    # hooks, even when the generated filenames stay the same or owners move chunks.
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${distance_owners})
    foreach(distance_input IN LISTS distance_owners)
        get_filename_component(distance_name "${distance_input}" NAME)
        set(distance_output "${CMAKE_CURRENT_BINARY_DIR}/hooked_chunks/${distance_name}")
        file(READ "${distance_input}" distance_content)
        foreach(hooked IN LISTS chunk_hooks)
            if(owner_${hooked} STREQUAL distance_input)
                string(REPLACE "void ${hooked}(void)" "void ${hooked}_original(void)"
                    distance_content "${distance_content}")
            endif()
        endforeach()
        if(MM3_NATIVE_FENCE_WAIT AND owner_sub_00344640 STREQUAL distance_input)
            mm3_add_fence_wait(distance_content)
        endif()
        foreach(dma_owner sub_00344900 sub_003449B0)
            if(owner_${dma_owner} STREQUAL distance_input)
                mm3_add_dma_publish(distance_content ${dma_owner})
            endif()
        endforeach()
        foreach(collision_owner sub_0013FE96 sub_0014E808)
            if(owner_${collision_owner} STREQUAL distance_input)
                mm3_fix_collision_calls(distance_content ${collision_owner})
            endif()
        endforeach()
        if(owner_sub_0023F09B STREQUAL distance_input)
            mm3_add_speedometer_readout(distance_content)
        endif()
        foreach(map_owner sub_0011CA25 sub_0011D1E8 sub_0011D808 sub_0011CAE8)
            if(owner_${map_owner} STREQUAL distance_input)
                mm3_add_map_zoom(distance_content ${map_owner})
            endif()
        endforeach()
        foreach(race_owner sub_00201BCA sub_0011CAE8 sub_00120091 sub_00116535 sub_0014BAE9 sub_0014C121)
            if(owner_${race_owner} STREQUAL distance_input)
                mm3_add_race_guidance(distance_content ${race_owner})
            endif()
        endforeach()
        if(owner_sub_001D137B STREQUAL distance_input)
            mm3_add_tree_contacts(distance_content)
        endif()
        if(owner_sub_0016AEDB STREQUAL distance_input)
            mm3_add_tree_mesh(distance_content)
        endif()
        if(owner_sub_0027AF28 STREQUAL distance_input)
            foreach(dsound_owner IN LISTS MM3_DSOUND_GUARD_FUNCTIONS)
                if(NOT owner_${dsound_owner} STREQUAL distance_input)
                    message(FATAL_ERROR "MM3 DirectSound ISR sync: ${dsound_owner} moved to another chunk")
                endif()
            endforeach()
            mm3_add_dsound_isr_sync(distance_content)
        endif()
        if(owner_sub_00195F91 STREQUAL distance_input)
            mm3_add_voice_seats(distance_content)
        endif()
        if(owner_sub_0012AC20 STREQUAL distance_input)
            mm3_add_contact_pair_limit(distance_content)
        endif()
        if(owner_sub_0018036E STREQUAL distance_input)
            mm3_add_early_car(distance_content)
        endif()
        foreach(bits_owner IN LISTS MM3_PLAYER_BITS_FUNCTIONS)
            if(owner_${bits_owner} STREQUAL distance_input)
                mm3_add_player_bits(distance_content ${bits_owner})
            endif()
        endforeach()
        foreach(tree_owner sub_0015BF5A sub_0015D2DD)
            if(owner_${tree_owner} STREQUAL distance_input)
                mm3_add_tree_render(distance_content ${tree_owner})
            endif()
        endforeach()
        if(owner_sub_0016F53C STREQUAL distance_input)
            mm3_add_city_blocks(distance_content)
        endif()
        if(owner_sub_0022D805 STREQUAL distance_input)
            mm3_add_city_size(distance_content)
        endif()
        mm3_add_split_screen(distance_content "${distance_input}")
        file(CONFIGURE OUTPUT "${distance_output}" CONTENT "${distance_content}" @ONLY)
        foreach(distance_property COMPILE_DEFINITIONS COMPILE_OPTIONS)
            get_source_file_property(distance_value "${distance_input}" ${distance_property})
            if(distance_value)
                set_property(SOURCE "${distance_output}" PROPERTY ${distance_property} "${distance_value}")
            endif()
        endforeach()
        list(REMOVE_ITEM RECOMP_GEN_SOURCES "${distance_input}")
        list(APPEND RECOMP_GEN_SOURCES "${distance_output}")
    endforeach()

    # Last, so the hooks and seams above still match the generated text: keep guest
    # registers and x87 slots in C locals between calls (xboxrecomp localize.py).
    option(MM3_LOCAL_REGISTERS "Keep guest registers in C locals between calls (faster)" ON)
    if(MM3_LOCAL_REGISTERS)
        find_package(Python3 REQUIRED COMPONENTS Interpreter)
        set(localize "${CMAKE_CURRENT_SOURCE_DIR}/tools/xboxrecomp/tools/recomp/localize.py")
        set(local_dir "${CMAKE_CURRENT_BINARY_DIR}/local_chunks")
        set(local_inputs ${RECOMP_GEN_SOURCES})
        list(FILTER local_inputs INCLUDE REGEX "/recomp_[0-9]+[.]c$")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${localize}" ${local_inputs})
        execute_process(COMMAND "${Python3_EXECUTABLE}" "${localize}" --out-dir "${local_dir}" ${local_inputs}
            COMMAND_ERROR_IS_FATAL ANY)
        foreach(local_input IN LISTS local_inputs)
            get_filename_component(local_name "${local_input}" NAME)
            foreach(local_property COMPILE_DEFINITIONS COMPILE_OPTIONS)
                get_source_file_property(local_value "${local_input}" ${local_property})
                if(local_value)
                    set_property(SOURCE "${local_dir}/${local_name}" PROPERTY ${local_property} "${local_value}")
                endif()
            endforeach()
            list(REMOVE_ITEM RECOMP_GEN_SOURCES "${local_input}")
            list(APPEND RECOMP_GEN_SOURCES "${local_dir}/${local_name}")
        endforeach()
    endif()

    set(${out} "${RECOMP_GEN_SOURCES}" PARENT_SCOPE)
endfunction()
