# Run as a SatLightSim POST_BUILD step: cmake -DDIR=<exe dir> -DKEEP=<current basename> -P PruneStaleExes.cmake
# Deletes SAT_LIGHT_SIM_V_*.exe/.pdb (and the extension-less macOS/Linux binary) in DIR that are not KEEP,
# so a version bump never leaves an older exe beside the new one for a launcher or a person to pick up.
# A file that is locked (an old exe still running) is skipped; the next build removes it.
file(GLOB _stale "${DIR}/SAT_LIGHT_SIM_V_*")
foreach(_f IN LISTS _stale)
    get_filename_component(_name "${_f}" NAME_WE)
    if(NOT _name STREQUAL KEEP AND NOT IS_DIRECTORY "${_f}")
        execute_process(COMMAND "${CMAKE_COMMAND}" -E rm -f "${_f}" RESULT_VARIABLE _rc ERROR_QUIET)
        if(_rc EQUAL 0)
            message(STATUS "Removed stale ${_f}")
        endif()
    endif()
endforeach()
