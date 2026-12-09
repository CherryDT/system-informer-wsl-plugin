# Generate native import slots and the baseline ordinal table from the same
# prepared SDK that supplies the declarations the plugin is compiled against.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/plugin/si-imports.txt"
    "${SYSTEM_INFORMER_SDK}/SystemInformer.def")
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/plugin/si-imports.txt" SI_IMPORTS)
file(STRINGS "${SYSTEM_INFORMER_SDK}/SystemInformer.def" SI_EXPORTS REGEX "^    ")
set(SI_GENERATED "")
foreach(SI_LINE IN LISTS SI_EXPORTS)
    if(SI_LINE MATCHES "^    ([A-Za-z0-9_]+) +@([0-9]+) ")
        if(CMAKE_MATCH_1 IN_LIST SI_IMPORTS)
            string(APPEND SI_GENERATED "SI_IMPORT(${CMAKE_MATCH_1}, ${CMAKE_MATCH_2})\n")
            list(REMOVE_ITEM SI_IMPORTS "${CMAKE_MATCH_1}")
        endif()
    endif()
endforeach()
if(SI_IMPORTS)
    message(FATAL_ERROR "SDK does not contain required System Informer APIs: ${SI_IMPORTS}")
endif()
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/si-imports.inc" CONTENT "${SI_GENERATED}")
