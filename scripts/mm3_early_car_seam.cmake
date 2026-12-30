# A car that arrives before its player: the game gives it to the player it did
# not find, a call through a null pointer that also leaves the stack crooked.
# mm3_players_early_car() (src/mm3_players.c) keeps the car for its player.
function(mm3_add_early_car source_variable)
    set(original "loc_0018047C: @\n")
    set(replacement "loc_0018047C: @\n    if (!MEM32(ebp + 0xC)) { extern void mm3_players_early_car(uint32_t)@ mm3_players_early_car(esi)@ goto loc_00180485@ }\n")
    set(content "${${source_variable}}")
    string(ASCII 59 semicolon)              # a ";" would split the list
    string(REPLACE "@" "${semicolon}" original "${original}")
    string(REPLACE "@" "${semicolon}" replacement "${replacement}")
    string(FIND "${content}" "\r\n" crlf)
    if(NOT crlf LESS 0)
        string(REPLACE "\n" "\r\n" original "${original}")
        string(REPLACE "\n" "\r\n" replacement "${replacement}")
    endif()
    string(FIND "${content}" "${original}" first)
    string(FIND "${content}" "${original}" last REVERSE)
    if(first LESS 0 OR NOT first EQUAL last)
        message(FATAL_ERROR "MM3 early car: function changed or already patched")
    endif()
    string(REPLACE "${original}" "${replacement}" content "${content}")
    set(${source_variable} "${content}" PARENT_SCOPE)
endfunction()
