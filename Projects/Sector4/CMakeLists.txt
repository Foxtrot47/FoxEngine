# Sector4's C++, which project.json names as "module".
file(GLOB_RECURSE _sources CONFIGURE_DEPENDS "Source/*.cpp")
list(REMOVE_ITEM _sources "${CMAKE_CURRENT_SOURCE_DIR}/Source/Module.cpp")
add_library(Sector4Game STATIC ${_sources}) # for the module and the tests
target_include_directories(Sector4Game PUBLIC Source)
target_link_libraries(Sector4Game PUBLIC FoxEngine FoxScripting)
fox_compile_options(Sector4Game)
if(MSVC)
    target_compile_options(Sector4Game PRIVATE /bigobj) # sol2
endif()
fox_add_game_module(Sector4 SOURCES Source/Module.cpp LIBRARIES Sector4Game)

if(BUILD_TESTING)
    foreach(_test IN ITEMS TrackNavTests RacingLineTests VehicleDashTests)
        add_executable(${_test} Tests/${_test}.cpp)
        target_link_libraries(${_test} PRIVATE Sector4Game)
        fox_compile_options(${_test})
        add_test(NAME ${_test} COMMAND ${_test})
        set_tests_properties(${_test} PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    endforeach()
    target_compile_definitions(RacingLineTests PRIVATE FOX_TEST_FIXTURE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/Tests/Fixtures")

    add_test(NAME Sector4Project COMMAND FoxProject --project "${CMAKE_CURRENT_SOURCE_DIR}" check)
    add_test(NAME Sector4ScriptTests COMMAND FoxProject --project "${CMAKE_CURRENT_SOURCE_DIR}" test)
    add_test(NAME Sector4ApiStubs COMMAND FoxProject --project "${CMAKE_CURRENT_SOURCE_DIR}" api --check)
    if(WIN32)
        fox_add_render_test(RenderParitySector4 "${CMAKE_CURRENT_SOURCE_DIR}"
            "${CMAKE_CURRENT_SOURCE_DIR}/Tests/Captures/parity.json" "${CMAKE_CURRENT_SOURCE_DIR}/Cache/Goldens/vulkan" "")
    endif()
endif()
