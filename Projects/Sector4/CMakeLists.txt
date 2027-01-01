if(BUILD_TESTING)
    add_test(NAME Sector4Project COMMAND FoxProject --project "${CMAKE_CURRENT_SOURCE_DIR}" check)
    add_test(NAME Sector4ScriptTests COMMAND FoxProject --project "${CMAKE_CURRENT_SOURCE_DIR}" test)
    if(WIN32)
        fox_add_render_test(RenderParitySector4 "${CMAKE_CURRENT_SOURCE_DIR}"
            "${CMAKE_CURRENT_SOURCE_DIR}/Tests/Captures/parity.json" "${CMAKE_CURRENT_SOURCE_DIR}/Cache/Goldens/vulkan" "")
    endif()
endif()
