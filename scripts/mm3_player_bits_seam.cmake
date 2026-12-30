# The game sends a player's number and place in 4 bits, enough for 16 players.
# The three writers and their three readers ask mm3_player_bits() instead
# (src/mm3_players.c): still 4, except between linked players.
set(MM3_PLAYER_BITS_FUNCTIONS sub_001813CA sub_0018217E sub_001FB6AC sub_00208B6D
    sub_0017FB36 sub_0017FF46)
set(mm3_player_bits_sub_001813CA 3) # player state: writer
set(mm3_player_bits_sub_0018217E 3) #               reader
set(mm3_player_bits_sub_001FB6AC 2) # car state: writer
set(mm3_player_bits_sub_00208B6D 1) #            reader
set(mm3_player_bits_sub_0017FB36 2) # new car: writer
set(mm3_player_bits_sub_0017FF46 2) #          reader
function(mm3_add_player_bits source_variable name)
    set(content "${${source_variable}}")
    string(FIND "${content}" "\nvoid ${name}(void)" start)
    if(start LESS 0)
        message(FATAL_ERROR "MM3 player bits: no definition of ${name}")
    endif()
    string(SUBSTRING "${content}" 0 ${start} before)
    string(SUBSTRING "${content}" ${start} -1 rest)
    string(FIND "${rest}" "\n}" end)
    string(SUBSTRING "${rest}" 0 ${end} body)
    string(SUBSTRING "${rest}" ${end} -1 after)
    set(original "PUSH32(esp, 4)\;")
    string(REPLACE "\\;" ";" original "${original}")
    set(count 0)
    set(left "${body}")
    string(FIND "${left}" "${original}" at)
    while(NOT at LESS 0)
        math(EXPR count "${count} + 1")
        math(EXPR at "${at} + 1")
        string(SUBSTRING "${left}" ${at} -1 left)
        string(FIND "${left}" "${original}" at)
    endwhile()
    if(NOT count EQUAL mm3_player_bits_${name})
        message(FATAL_ERROR "MM3 player bits: ${name} has ${count} 4-bit fields, not ${mm3_player_bits_${name}}")
    endif()
    string(REPLACE "${original}" "{ extern uint32_t mm3_player_bits(void); uint32_t _bits = mm3_player_bits(); PUSH32(esp, _bits); }" body "${body}")
    set(${source_variable} "${before}${body}${after}" PARENT_SCOPE)
endfunction()
