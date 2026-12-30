# The city is a grid of 400 m blocks, and the title loads and draws the 3x3 around each camera: only
# 400 m is sure to be there, and its view distance stops at 95 % of that. The extended view reaches
# 760 m, so blocks appeared in plain sight as they loaded. These edits turn the fixed one block each way
# into mm3_city_reach (src/mods/draw_distance.c), give the city object room for 25 visibility records
# in place of 9, and load the nearest missing block first.
#
# The queue of building walls keeps a block's owner and its share of the three vertex pools, for 9
# blocks: with a tenth in view that one's walls were missing until the camera turned. Its tables for 25
# go behind the 0x1F98-byte object: owners at 0x1F98, then first vertex and count for the two streams
# (0x2000, 0x2114: three times the 0x5C bytes the streams are apart) and the far walls (0x21E0).

# Replace old, which must stand exactly once between the label and the next one.
function(mm3_city_edit source_variable label old new)
    set(content "${${source_variable}}")
    string(FIND "${content}" "\nloc_${label}: ;" begin)
    string(FIND "${content}" "\nloc_${label}: ;" last REVERSE)
    if(begin LESS 0 OR NOT begin EQUAL last)
        message(FATAL_ERROR "MM3 city blocks: label ${label} is missing or duplicated")
    endif()
    math(EXPR inside "${begin} + 1")
    string(SUBSTRING "${content}" 0 ${inside} before)
    string(SUBSTRING "${content}" ${inside} -1 block)
    string(FIND "${block}" "\nloc_" end)
    string(SUBSTRING "${block}" ${end} -1 after)
    string(SUBSTRING "${block}" 0 ${end} block)
    string(FIND "${block}" "${old}" first)
    string(FIND "${block}" "${old}" second REVERSE)
    if(first LESS 0 OR NOT first EQUAL second)
        message(FATAL_ERROR "MM3 city blocks: '${old}' is not once in ${label}")
    endif()
    string(REPLACE "${old}" "${new}" block "${block}")
    set(${source_variable} "${before}${block}${after}" PARENT_SCOPE)
endfunction()

# Chunk with the city itself. 0x153D4 is the end of the Xbox object, 0x18 a visibility record.
function(mm3_add_city_blocks source_variable)
    set(c "${${source_variable}}")
    # First and last block of: the next load, the first loads, both drawing passes.
    foreach(label 0016D0C1 0016D0E9 0016E30F 0016E331 0016F8B4 0016F8D8 0016F9D6 0016F9FA)
        mm3_city_edit(c ${label} "eax = ecx + -1;" "{ extern int mm3_city_reach; eax = ecx - mm3_city_reach; }")
    endforeach()
    foreach(label 0016D0D7 0016D0F6 0016E321 0016E33D 0016F8C6 0016F8E8 0016F9E8 0016FA0A)
        mm3_city_edit(c ${label} "ecx++;" "{ extern int mm3_city_reach; ecx += mm3_city_reach; }")
    endforeach()
    # A loaded block is given up when it is farther than that from every camera.
    foreach(label 0016C480 0016C490)
        mm3_city_edit(c ${label} "_fb = (uint32_t)(1) & 0xFFFFFFFFu;"
            "{ extern int mm3_city_reach; _fb = (uint32_t)mm3_city_reach; }")
    endforeach()
    # The native scan reuses the incoming camera-array stack slot for a loop
    # bound. Save it at entry and keep the native camera index and array stride.
    mm3_city_edit(c 0016D036 "loc_0016D036: ;" "loc_0016D036: ;
    const uint32_t camera_positions = MEM32(esp + 4);")
    mm3_city_edit(c 0016D136 "loc_0016D136: ;" "loc_0016D136: ;
    { extern uint32_t mm3_city_nearest(uint32_t, uint32_t, uint32_t, uint32_t);
      uint32_t view = MEM32(esi + 0x15228);
      uint32_t position = view < MEM32(ebp + 0xC) ? camera_positions + 12 * view : 0;
      uint32_t block = mm3_city_nearest(esi, MEM32(ebp + view * 4 + -24),
                                        MEM32(ebp + view * 4 + -16), position);
      ecx = block & 0xFFFFu; ebx = block >> 16; }")
    mm3_city_edit(c 0016F59F "eax = eax + eax * 8;"
        "{ extern uint32_t mm3_city_blocks(uint32_t); eax = mm3_city_blocks(eax); }")
    mm3_city_edit(c 0016CBA1 "eax = MEM32(ebx + 0x15064);"
        "{ extern uint32_t mm3_city_pages(uint32_t); eax = mm3_city_pages(ebx); }")
    foreach(label 0016F51C 0016F544)
        mm3_city_edit(c ${label} "PUSH32(esp, 9);" "PUSH32(esp, 25);")
        mm3_city_edit(c ${label} "0x1522C" "0x153D4")
    endforeach()
    foreach(label 0016F919 0016FA3E 0016FAD3)
        mm3_city_edit(c ${label} "0x1522C" "0x153D4")
    endforeach()
    # The wall queue: its size, a new block, then who adds to the last block, then drawing.
    mm3_city_edit(c 0016F613 "PUSH32(esp, 0x1F98);" "PUSH32(esp, MM3_WALL_QUEUE_BYTES);")
    mm3_city_edit(c 00162DE7 "_fb = (uint32_t)(9) &" "_fb = (uint32_t)(MM3_WALL_BLOCKS) &")
    mm3_city_edit(c 00162DF9 "ecx * 4 + 0x1E50" "ecx * 4 + 0x1F98")
    mm3_city_edit(c 00162E0E "esi = ecx + esi * 8 + 0x1E78;" "esi = ecx * 3 + esi * 8 + 0x2000;")
    mm3_city_edit(c 00162E0E "esi = ecx + esi * 8;" "esi = ecx * 3 + esi * 8 + (0x2000 - 0x1E78);")
    mm3_city_edit(c 00162E3F "MEM32(eax + ecx * 8 + 0x1F30) = edx;" "MEM32(eax + ecx * 8 + 0x21E0) = edx;")
    mm3_city_edit(c 00162E3F "MEM32(eax + ecx * 8 + 0x1F34) = MEM32(eax + ecx * 8 + 0x1F34) & 0;"
        "MEM32(eax + ecx * 8 + 0x21E4) = 0;")
    mm3_city_edit(c 00162E7E "edx * 4 + 0x1E4C" "edx * 4 + 0x1F94")
    mm3_city_edit(c 00162F18 "ebx * 8 + 0x1F28;" "ebx * 8 + 0x21D8;")
    mm3_city_edit(c 00162FA5 "ebx = ecx + ebx * 8 + -8;"
        "ebx = esi + (ecx - esi - 0x1E78) * 3 + 0x2000 + ebx * 8 - 8;")
    mm3_city_edit(c 0016352B "eax = edi + 0x1E50;" "eax = edi + 0x1F98;")
    mm3_city_edit(c 0016352B "ebx = ecx + -80;" "ebx = edi + (ecx - edi - 0x1ECC) * 3 + 0x2004;")
    mm3_city_edit(c 00163607 "eax = edi + 0x1E50;" "eax = edi + 0x1F98;")
    mm3_city_edit(c 00163607 "ebx = edi + 0x1F34;" "ebx = edi + 0x21E4;")
    # The lit facade table also fills in dense areas. Move the entire array
    # behind the block tables and keep its construction, appends, draw and
    # destruction on the same layout. The vertex streams have their own limits.
    mm3_city_edit(c 00162E6D "_fb = (uint32_t)(0x40) &" "_fb = (uint32_t)(MM3_WALL_LIGHT_BATCHES) &")
    mm3_city_edit(c 00162E7E "eax = eax + ecx + 0x4C;
    MEM32(eax + 0x6C)" "eax = eax + ecx + MM3_WALL_LIGHT_BASE;
    MEM32(eax + 0x6C)")
    mm3_city_edit(c 00162E7E "eax = eax + ecx + 0x4C;
    MEM32(ecx + 0x1E4C)" "eax = eax + ecx + MM3_WALL_LIGHT_BASE;
    MEM32(ecx + 0x1E4C)")
    mm3_city_edit(c 00162ECD "ecx = esi + ecx + 0x40;" "ecx = esi + ecx + MM3_WALL_LIGHT_BASE - 0xC;")
    mm3_city_edit(c 001630A7 "PUSH32(esp, 0x40);" "PUSH32(esp, MM3_WALL_LIGHT_BATCHES);")
    mm3_city_edit(c 001630A7 "eax = esi + 0x4C;" "eax = esi + MM3_WALL_LIGHT_BASE;")
    mm3_city_edit(c 0016371C "ebx = edi + 0xB8;" "ebx = edi + MM3_WALL_LIGHT_BASE + 0x6C;")
    mm3_city_edit(c 001638F6 "PUSH32(esp, 0x40);" "PUSH32(esp, MM3_WALL_LIGHT_BATCHES);")
    mm3_city_edit(c 001638F6 "(uint32_t)(0x4C)" "(uint32_t)(MM3_WALL_LIGHT_BASE)")
    mm3_city_edit(c 001638F6 "ebx = ebx + 0x4C;" "ebx = ebx + MM3_WALL_LIGHT_BASE;")
    set(${source_variable} "#include \"mm3_wall_queue.h\"
${c}" PARENT_SCOPE)
endfunction()

function(mm3_add_city_size source_variable)
    set(c "${${source_variable}}")
    mm3_city_edit(c 0022D822 "PUSH32(esp, 0x153D4);" "PUSH32(esp, 0x153D4 + 25 * 0x18);")
    set(${source_variable} "${c}" PARENT_SCOPE)
endfunction()
