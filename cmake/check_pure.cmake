# Fails when the pure part (include/{model,base,sim}, src/{model,base,sim},
# tests) includes a header that is not pure: game/ (reads the game), host/,
# ui/, app/ (the overlay). Run by the check-pure target on every build.
file(GLOB_RECURSE files
    "${SRC}/include/model/*" "${SRC}/include/base/*" "${SRC}/include/sim/*"
    "${SRC}/src/model/*" "${SRC}/src/sim/*" "${SRC}/tests/*")
file(GLOB base_sources "${SRC}/src/base/*")
foreach(f ${base_sources})
    # The Windows half of the event log is the overlay's.
    if (NOT f MATCHES "_win\\.cpp$")
        list(APPEND files "${f}")
    endif()
endforeach()
set(bad "")
foreach(f ${files})
    file(STRINGS "${f}" lines REGEX "^#include \"(game|host|ui|app)/")
    foreach(l ${lines})
        file(RELATIVE_PATH rel "${SRC}" "${f}")
        string(APPEND bad "  ${rel}: ${l}\n")
    endforeach()
endforeach()
if (bad)
    message(FATAL_ERROR "The pure part includes what is not pure:\n${bad}")
endif()
