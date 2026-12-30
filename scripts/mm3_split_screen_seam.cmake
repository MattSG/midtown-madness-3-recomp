# Split screen for three and four players (src/mods/split_screen.c). The Xbox renderer keeps two camera
# pointers, then the current camera and the split flag; those two move to the end of a larger object, so
# cameras three and four follow the first two and the game's own loops reach them. The rest gives room for
# four where the title keeps two on its stack, and draws every camera into its own part of the screen.

# One edit (mm3_city_edit) in the chunk that owns function sub; owner_* belong to the caller.
macro(mm3_split_edit sub label old new)
    if(owner_${sub} STREQUAL input)
        mm3_city_edit(c ${label} "${old}" "${new}")
        set(edited 1)
    endif()
endmacro()

set(MM3_SPLIT_FUNCTIONS sub_000E01C2 sub_000204C6 sub_000209E8 sub_00123BD4 sub_00124E61 sub_00126D8C sub_0016D036 sub_001827C2 sub_001A6412 sub_001A65D1
    sub_001A66C5 sub_001A6713 sub_001A67BA sub_001A6875 sub_001A68D0 sub_001A6B0D sub_001A6CE3 sub_00228CCF
    sub_00199B3C sub_00199EF3 sub_001E27CC sub_001E3825 sub_001E44B6 sub_001E4255 sub_001EC40C sub_001EC4A0
    sub_001EC520 sub_001EC641 sub_001EC85C sub_001EC88D sub_001EC8E6 sub_001ECCD0 sub_001ECD56 sub_001F33CF sub_001F91F0
    sub_0020894C sub_00221B89 sub_0022D735 sub_0022D805 sub_0022DBBF sub_002293CF)

function(mm3_add_split_screen source_variable input)
    set(c "${${source_variable}}")
    set(edited 0)
    # The renderer: 8 bytes more; current camera 0x5C -> 0x8C, split flag 0x60 -> 0x90.
    mm3_split_edit(sub_001ECD56 001ECD56 "0x8C" "0x94")
    mm3_split_edit(sub_001ECCD0 001ECCDF "MEM32(esi + 0x60) = ebx;"
        "MEM32(esi + 0x90) = ebx; MEM32(esi + 0x60) = 0;")
    mm3_split_edit(sub_001ECCD0 001ECCDF "MEM32(esi + 0x5C)" "MEM32(esi + 0x8C) = MEM32(esi + 0x5C)")
    mm3_split_edit(sub_001EC40C 001EC433 "_fb = (uint32_t)(2)" "_fb = (uint32_t)(4)")
    mm3_split_edit(sub_001EC40C 001EC441 "MEM32(edi + 0x60) = MEM32(edi + 0x60) & 0;" "MEM32(edi + 0x90) = 0;")
    mm3_split_edit(sub_001EC641 001EC641 "PUSH32(esp, 2);" "PUSH32(esp, 4);")
    mm3_split_edit(sub_001EC4A0 001EC4A0 "0x5C" "0x8C")
    mm3_split_edit(sub_001EC520 001EC5F2 "0x5C" "0x8C")
    mm3_split_edit(sub_001EC520 001EC619 "0x5C" "0x8C")
    mm3_split_edit(sub_001EC85C 001EC865 "0x5C" "0x8C")
    mm3_split_edit(sub_001EC88D 001EC899 "0x5C" "0x8C")
    mm3_split_edit(sub_001EC88D 001EC8BB "0x5C" "0x8C")
    mm3_split_edit(sub_002293CF 002294C5 "0x5C" "0x8C")
    mm3_split_edit(sub_00124E61 00124E9D "MEM32(eax + 0x60) = MEM32(eax + 0x60) & 0;" "MEM32(eax + 0x90) = 0;")
    mm3_split_edit(sub_001E44B6 001E450E "MEM32(eax + 0x50) = 2;" "MEM32(eax + 0x50) = mm3_split_count;")
    mm3_split_edit(sub_001E44B6 001E450E "0x60" "0x90")
    mm3_split_edit(sub_001E44B6 001E451A "MEM32(eax + 0x60) = MEM32(eax + 0x60) & 0;" "MEM32(eax + 0x90) = 0;")
    mm3_split_edit(sub_000204C6 000205DD "0x60" "0x90")
    mm3_split_edit(sub_000204C6 00020640 "MEM32(esi + 0x60) = MEM32(esi + 0x60) & 0;" "MEM32(esi + 0x90) = 0;")
    mm3_split_edit(sub_000209E8 00020AD7 "0x60" "0x90")

    # Drawing: one pass of the second camera's code for each camera after the first.
    mm3_split_edit(sub_001EC8E6 001EC91F "0x5C" "0x8C")
    mm3_split_edit(sub_001EC8E6 001EC97D "0x60" "0x90")
    mm3_split_edit(sub_001EC8E6 001EC97D "eax--;" "eax--; mm3_split_view = 0;")
    mm3_split_edit(sub_001EC8E6 001EC984 "0x5C" "0x8C")
    mm3_split_edit(sub_001EC8E6 001EC993 "0x5C" "0x8C")
    mm3_split_edit(sub_001EC8E6 001EC9C7 "MEM32(edi + 0x5C)" "MEM32(edi + 0x8C)")
    mm3_split_edit(sub_001EC8E6 001EC9C7 "PUSH32(esp, eax);" "mm3_split_rect(eax, ebp + 0x30); PUSH32(esp, eax);")
    mm3_split_edit(sub_001EC8E6 001ECA3A "0x5C" "0x8C")
    mm3_split_edit(sub_001EC8E6 001ECA45 "PUSH32(esp, MEM32(ebp + 0x78));"
        "PUSH32(esp, MEM32(ebp + 0x78)); mm3_split_view = 1;")
    mm3_split_edit(sub_001EC8E6 001ECA59 "MEM32(edi + 0x5C)" "MEM32(edi + 0x8C)")
    mm3_split_edit(sub_001EC8E6 001ECA59 "MEM32(edi + 0x58)" "MEM32(edi + 0x54 + mm3_split_view * 4)")
    mm3_split_edit(sub_001EC8E6 001ECA59 "PUSH32(esp, 0x001ECA8Eu);"
        "mm3_split_rect(eax, ebp + 0x30); PUSH32(esp, 0x001ECA8Eu);")
    foreach(label 001EC9FF 001ECA8E)
        mm3_split_edit(sub_001EC8E6 ${label} "0x5C" "0x8C")
        mm3_split_edit(sub_001EC8E6 ${label} "MEMF(0x3BA3E4)" "mm3_split_aspect()")
        mm3_split_edit(sub_001EC8E6 ${label} "MEMF(0x3BA3E8)" "mm3_split_fov()")
    endforeach()
    mm3_split_edit(sub_001EC8E6 001ECAD2 "= 1;" "= mm3_split_view;")
    mm3_split_edit(sub_001EC8E6 001ECADC "0x5C" "0x8C")
    mm3_split_edit(sub_001EC8E6 001ECAFB "eax = ebp + 0x30;"
        "if (mm3_split_view && ++mm3_split_view < mm3_split_count) goto loc_001ECA59;\n    eax = ebp + 0x30;")
    mm3_split_edit(sub_001EC8E6 001ECB3D "MEM32(edi + 0x5C) = MEM32(edi + 0x5C) & 0;" "MEM32(edi + 0x8C) = 0;")

    # Starting a race: the players, their cameras and the city's cameras.
    mm3_split_edit(sub_00123BD4 00123C00 "= 2;" "= mm3_split_begin(MEM32(ebp + 4));")
    # The profile holds two car choices and names: that of player three or four takes the place of player two's.
    mm3_split_edit(sub_00123BD4 00123CB8 "esi = MEM32(ebp + 8);"
        "esi = MEM32(ebp + 8); mm3_split_player = ebx; ebx = mm3_split_choice(ebx);")
    mm3_split_edit(sub_00123BD4 00123CEC "ebx++;" "mm3_split_choice(mm3_split_player); ebx = mm3_split_player + 1u;")
    mm3_split_edit(sub_001827C2 001828A9 "MEM32(eax + 4)" "(MEM32(eax + 4) & 1u)")
    mm3_split_edit(sub_001E3825 001E3B3C "(0x5C)" "(0x54 + 4 * mm3_split_count)")
    mm3_split_edit(sub_001E4255 001E426E "ecx++;" "ecx = ecx ? mm3_split_count : 1;")

    mm3_split_edit(sub_001F33CF 001F3414 "_fb = (uint32_t)(MEM32(edi + 0x14))" "_fb = (uint32_t)(mm3_split_pause_pad(ebx))")

    # Two cameras' worth of stack becomes four's; a local array is moved down below the frame.
    mm3_split_edit(sub_0016D036 0016D036 "esp - 0x18;" "esp - 0x28;")
    mm3_split_edit(sub_0016D036 0016D0A6 "+ -16;" "+ -24;")
    mm3_split_edit(sub_0016D036 0016D0A6 "edi * 4 + -24;\n    PUSH32(esp, eax);\n    g_ebp" "edi * 4 + -40;\n    PUSH32(esp, eax);\n    g_ebp")
    mm3_split_edit(sub_0016D036 0016D0C1 "+ -24" "+ -40")
    mm3_split_edit(sub_0016D036 0016D0E9 "+ -16" "+ -24")
    mm3_split_edit(sub_0016D036 0016D136 "ebp + -24;" "ebp + -40;")
    mm3_split_edit(sub_0016D036 0016D136 "ebp + -16;" "ebp + -24;")
    mm3_split_edit(sub_0016D036 0016D136 "view * 4 + -24)" "view * 4 + -40)")
    mm3_split_edit(sub_0016D036 0016D136 "view * 4 + -16)" "view * 4 + -24)")
    mm3_split_edit(sub_001F91F0 001F91F0 "esp - 0x24;" "esp - 0x3C;")
    mm3_split_edit(sub_001F91F0 001F9220 "ebp + -36;" "ebp + -60;")
    mm3_split_edit(sub_0020894C 0020894C "esp - 0x38;" "esp - 0x50;")
    mm3_split_edit(sub_0020894C 0020897D "ebp + -56;" "ebp + -80;")
    mm3_split_edit(sub_0020894C 002089E5 "ebp + -56;" "ebp + -80;")
    mm3_split_edit(sub_0022D735 0022D735 "esp - 0x2C;" "esp - 0x44;")
    mm3_split_edit(sub_0022D735 0022D795 "ebp + -44;" "ebp + -68;")
    mm3_split_edit(sub_0022D735 0022D7E6 "ebp + -44;" "ebp + -68;")

    # What hides behind buildings, per camera: slots three and four stand after the object's last field.
    mm3_split_edit(sub_001A6412 001A6412 "(uint32_t)((int32_t)eax * (int32_t)0x58);" "MM3_SPLIT_SLOT(eax);")
    mm3_split_edit(sub_001A65D1 001A65DF "(uint32_t)((int32_t)eax * (int32_t)0x58);" "MM3_SPLIT_SLOT(eax);")
    mm3_split_edit(sub_001A66C5 001A66CF "(uint32_t)((int32_t)eax * (int32_t)0x58);" "MM3_SPLIT_SLOT(eax);")
    mm3_split_edit(sub_001A6713 001A6713 "(uint32_t)((int32_t)eax * (int32_t)0x58);" "MM3_SPLIT_SLOT(eax);")
    mm3_split_edit(sub_001A67BA 001A67CA "(uint32_t)((int32_t)eax * (int32_t)0x58);" "MM3_SPLIT_SLOT(eax);")
    mm3_split_edit(sub_001A68D0 001A68D0 "(uint32_t)((int32_t)eax * (int32_t)0x58);" "MM3_SPLIT_SLOT(eax);")
    mm3_split_edit(sub_001A6B0D 001A6B2B "(uint32_t)((int32_t)ecx * (int32_t)0x58);" "MM3_SPLIT_SLOT(ecx);")
    mm3_split_edit(sub_001A6CE3 001A6D57 "esi = esi + 0x58;"
        "esi = esi + (MEM32(ebp + -4) + 1 == MEM32(ebp + 8) ? 0x68 : 0x58);")
    mm3_split_edit(sub_001A6875 001A689C "esi = esi + 0x58;" "esi = esi + (ebx == 2 ? 0x68 : 0x58);")
    mm3_split_edit(sub_00228CCF 00228CFF "PUSH32(esp, 0xE4);" "PUSH32(esp, 0x194);")
    mm3_split_edit(sub_00228CCF 00228D18 "PUSH32(esp, 2);" "PUSH32(esp, 4);")

    # Whether a view sees a car: views three and four wrote over the car's lamps and parts.
    mm3_split_edit(sub_000E01C2 000E029C "ebx + edi * 4 + 0x11C" "MM3_SPLIT_CAR(ebx, edi)")
    mm3_split_edit(sub_000E01C2 000E029C "& 0xFFFFFFFDu" "& ~MM3_SPLIT_BIT(2, edi)")
    mm3_split_edit(sub_000E01C2 000E0378 "| 2;" "| MM3_SPLIT_BIT(2, MEM32(ebp + 0xC));")

    # What only knows two cameras keeps the first two: maps, traffic, the sound's mean of the cameras.
    mm3_split_edit(sub_00126D8C 00126DB8 "MEM32(ebp + 0x14)" "MM3_SPLIT_TWO(MEM32(ebp + 0x14))")
    mm3_split_edit(sub_0022D805 0022D8BD "MEM32(ebp + 0x78) = eax;" "MEM32(ebp + 0x78) = MM3_SPLIT_TWO(eax);")
    mm3_split_edit(sub_001E27CC 001E2946 "MEM32(eax + 0x50)" "MM3_SPLIT_TWO(MEM32(eax + 0x50))")
    mm3_split_edit(sub_0022DBBF 0022DC1B "MEM32(esi + 0x50)" "MM3_SPLIT_TWO(MEM32(esi + 0x50))")
    mm3_split_edit(sub_00199B3C 00199B57 "MEM32(ecx + 0x50)" "MM3_SPLIT_TWO(MEM32(ecx + 0x50))")
    mm3_split_edit(sub_00199EF3 00199FD2 "MEM32(eax + 0x50)" "MM3_SPLIT_TWO(MEM32(eax + 0x50))")
    mm3_split_edit(sub_00221B89 00221B9C "MEM32(ecx + 0x50)" "MM3_SPLIT_TWO(MEM32(ecx + 0x50))")
    # The map's and the speedometer's drawing; their own seams look for the title's names, so this is last.
    foreach(name sub_0011D808 sub_0023F09B)
        if(owner_${name} STREQUAL input)
            string(REPLACE "void ${name}(void)" "void ${name}_original(void)" c "${c}")
        endif()
    endforeach()
    if(edited)
        set(c "#include \"${CMAKE_CURRENT_SOURCE_DIR}/src/mods/split_screen.h\"\n${c}")
    endif()
    set(${source_variable} "${c}" PARENT_SCOPE)
endfunction()
