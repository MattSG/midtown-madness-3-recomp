# The voice-chat table's constructor makes 8 seats of 0x4C bytes, and adding a
# player checks no bound, so the ninth writes past the table. A linked game takes
# more players (src/mm3_players.c): make 64 seats.
function(mm3_add_voice_seats source_variable)
    set(content "${${source_variable}}")
    string(FIND "${content}" "\r\n" crlf)
    foreach(edit
        "PUSH32(esp, 0x260)|=PUSH32(esp, 0x1300)"
        "PUSH32(esp, 0x1959F2)|\n    PUSH32(esp, 8)|=PUSH32(esp, 0x1959F2)|\n    PUSH32(esp, 64)"
        "_fa = (uint32_t)(edi) & 0xFFFFFFFFu| _fb = (uint32_t)(0x260) & 0xFFFFFFFFu|=_fa = (uint32_t)(edi) & 0xFFFFFFFFu| _fb = (uint32_t)(0x1300) & 0xFFFFFFFFu")
        # "|" stands for ";", which would split the list; "|=" parts old from new.
        string(FIND "${edit}" "|=" middle)
        string(SUBSTRING "${edit}" 0 ${middle} original)
        math(EXPR middle "${middle} + 2")
        string(SUBSTRING "${edit}" ${middle} -1 replacement)
        foreach(text original replacement)
            string(REPLACE "|" "\;" ${text} "${${text}}")
            string(REPLACE "\\;" ";" ${text} "${${text}}")
            if(NOT crlf LESS 0)
                string(REPLACE "\n" "\r\n" ${text} "${${text}}")
            endif()
        endforeach()
        string(FIND "${content}" "${original}" first)
        string(FIND "${content}" "${original}" last REVERSE)
        if(first LESS 0 OR NOT first EQUAL last)
            message(FATAL_ERROR "MM3 voice seats: constructor changed or already patched: ${original}")
        endif()
        string(REPLACE "${original}" "${replacement}" content "${content}")
    endforeach()
    set(${source_variable} "${content}" PARENT_SCOPE)
endfunction()
