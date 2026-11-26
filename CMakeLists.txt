cmake_minimum_required(VERSION 3.20)
project(FoxEngine VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(FOX_DEFAULT_PROJECT "${CMAKE_SOURCE_DIR}/Projects/Showcase" CACHE PATH "Default game project directory")
get_filename_component(FOX_DEFAULT_PROJECT "${FOX_DEFAULT_PROJECT}" ABSOLUTE BASE_DIR "${CMAKE_SOURCE_DIR}")

add_subdirectory(Engine)
add_subdirectory(Player)
add_subdirectory(Editor)
add_subdirectory(Tools/FoxCook)
add_subdirectory(Tools/FoxProject)

include(CTest)
if(BUILD_TESTING)
    add_executable(LevelAssetTests Tests/LevelAssetTests.cpp)
    target_link_libraries(LevelAssetTests PRIVATE FoxEngine)
    target_compile_options(LevelAssetTests PRIVATE /W4 /WX /MP)
    target_compile_definitions(LevelAssetTests PRIVATE FOX_TEST_FIXTURE_ROOT="${CMAKE_SOURCE_DIR}/Tests/Fixtures")
    add_test(NAME LevelAssetTests COMMAND LevelAssetTests)
    set_tests_properties(LevelAssetTests PROPERTIES WORKING_DIRECTORY "${FOX_DEFAULT_PROJECT}")

    add_executable(EditorCameraTests Tests/EditorCameraTests.cpp Editor/src/EditorCamera.cpp)
    target_include_directories(EditorCameraTests PRIVATE Editor/src)
    target_link_libraries(EditorCameraTests PRIVATE FoxEngine)
    target_compile_options(EditorCameraTests PRIVATE /W4 /WX /MP)
    add_test(NAME EditorCameraTests COMMAND EditorCameraTests)
    set_tests_properties(EditorCameraTests PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")

    add_executable(EditorUndoTests Tests/EditorUndoTests.cpp
        Editor/src/EditorEntityOps.cpp Editor/src/EditorUndo.cpp)
    target_include_directories(EditorUndoTests PRIVATE Editor/src)
    target_link_libraries(EditorUndoTests PRIVATE FoxEngine)
    target_compile_options(EditorUndoTests PRIVATE /W4 /WX /MP)
    add_test(NAME EditorUndoTests COMMAND EditorUndoTests)
    set_tests_properties(EditorUndoTests PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")

    add_executable(EditorMcpTests Tests/EditorMcpTests.cpp
        Editor/src/EditorMcpHttp.cpp Editor/src/EditorMcpProtocol.cpp)
    target_include_directories(EditorMcpTests PRIVATE Editor/src)
    target_link_libraries(EditorMcpTests PRIVATE FoxEngine ws2_32)
    target_compile_options(EditorMcpTests PRIVATE /W4 /WX /MP)
    add_test(NAME EditorMcpTests COMMAND EditorMcpTests)
    set_tests_properties(EditorMcpTests PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")

    add_executable(PhysicsWorldTests Tests/PhysicsWorldTests.cpp)
    target_link_libraries(PhysicsWorldTests PRIVATE FoxEngine)
    target_compile_options(PhysicsWorldTests PRIVATE /W4 /WX /MP)
    add_test(NAME PhysicsWorldTests COMMAND PhysicsWorldTests)
    set_tests_properties(PhysicsWorldTests PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")

    add_executable(VehicleTests Tests/VehicleTests.cpp)
    target_link_libraries(VehicleTests PRIVATE FoxEngine)
    target_compile_options(VehicleTests PRIVATE /W4 /WX /MP)
    add_test(NAME VehicleTests COMMAND VehicleTests)
    set_tests_properties(VehicleTests PROPERTIES WORKING_DIRECTORY "${FOX_DEFAULT_PROJECT}")

    add_executable(VehicleSoundTests Tests/VehicleSoundTests.cpp)
    target_link_libraries(VehicleSoundTests PRIVATE FoxEngine)
    target_compile_options(VehicleSoundTests PRIVATE /W4 /WX /MP)
    add_test(NAME VehicleSoundTests COMMAND VehicleSoundTests)

    # The LuaLS reference is generated from the bindings; fail when it drifts.
    add_test(NAME LuaApiStubs COMMAND FoxProject api --check)
    add_test(NAME ShowcaseProject COMMAND FoxProject --project "${FOX_DEFAULT_PROJECT}" check)
    add_test(NAME ShowcaseScriptTests COMMAND FoxProject --project "${FOX_DEFAULT_PROJECT}" test)
    # Each broken actor placement in the fixture must surface as exactly one error.
    add_test(NAME ActorPlacementCheck
        COMMAND FoxProject --project "${CMAKE_SOURCE_DIR}/Tests/Fixtures/ActorCheckProject" check)
    set_tests_properties(ActorPlacementCheck PROPERTIES PASS_REGULAR_EXPRESSION "check: 7 error\\(s\\), 0 warning\\(s\\)")
endif()
