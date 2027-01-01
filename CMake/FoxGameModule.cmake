# fox_add_game_module(<Name> SOURCES <file>... [LIBRARIES <target>...])
# The C++ of a game: project.json names it as "module". It goes to bin/<Config>/Modules, where the
# player, the editor and FoxProject look for it; building one of them builds the module too.
function(fox_add_game_module _name)
    cmake_parse_arguments(PARSE_ARGV 1 _arg "" "" "SOURCES;LIBRARIES")
    add_library(${_name} MODULE ${_arg_SOURCES})
    target_link_libraries(${_name} PRIVATE FoxEngine FoxScripting ${_arg_LIBRARIES})
    set_target_properties(${_name} PROPERTIES
        PREFIX ""
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/$<CONFIG>/Modules"
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/$<CONFIG>/Modules"
        NO_SONAME ON
        BUILD_WITH_INSTALL_RPATH ON
        INSTALL_RPATH "$ORIGIN/..")
    fox_compile_options(${_name})
    if(MSVC)
        target_compile_options(${_name} PRIVATE /bigobj) # sol2
    endif()
    foreach(_host IN ITEMS Player Editor FoxProject)
        add_dependencies(${_host} ${_name})
    endforeach()
endfunction()
