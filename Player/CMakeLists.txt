file(GLOB_RECURSE PLAYER_SOURCES "src/*.cpp")

# The generic game player: reads project.json and runs the project's scripts.
# `FoxProject publish` copies it next to the game content as <ProjectName>.exe.
add_executable(Player WIN32 ${PLAYER_SOURCES})

target_link_libraries(Player PRIVATE FoxEngine)

fox_compile_options(Player)

set_target_properties(Player PROPERTIES
    OUTPUT_NAME "FoxPlayer"
    VS_DEBUGGER_WORKING_DIRECTORY "${FOX_DEFAULT_PROJECT}"
)
if(NOT WIN32)
    set(_steam "")
    if(TARGET Steam::api)
        set(_steam "$<TARGET_FILE:Steam::api>")
    endif()
    add_custom_command(TARGET Player POST_BUILD
        COMMAND ${CMAKE_COMMAND} "-DPLAYER=$<TARGET_FILE:Player>" "-DENGINE=$<TARGET_FILE:FoxEngine>"
            "-DCORE=$<TARGET_FILE:FoxCore>" "-DOUTPUT=$<TARGET_FILE_DIR:Player>/publish"
            "-DSTEAM=${_steam}" "-DLIBRARIES=${_VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/lib" -P "${CMAKE_CURRENT_SOURCE_DIR}/StageLinux.cmake"
        VERBATIM)
endif()
