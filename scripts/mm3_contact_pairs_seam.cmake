# The physics step collects touching bodies in a table of 128 pairs on its stack.
# The collector gets that number but never looks at it: enough cars in one heap
# (17 all touching, or more players at the start) write past the table.
function(mm3_add_contact_pair_limit source_variable)
    set(original "loc_0012ACDD: @\n")
    set(replacement "loc_0012ACDD: @\n    if (MEM32(MEM32(ebp + 0x10)) >= MEM32(ebp + 0x14)) goto loc_0012ACEF@\n")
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
        message(FATAL_ERROR "MM3 contact pairs: collector changed or already patched")
    endif()
    string(REPLACE "${original}" "${replacement}" content "${content}")
    set(${source_variable} "${content}" PARENT_SCOPE)
endfunction()
