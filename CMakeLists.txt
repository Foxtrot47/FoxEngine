cmake_minimum_required(VERSION 3.20)

# Force Release vcpkg packages across all build configurations (fast Debug builds
# with unoptimized engine code + full PDBs while third-party deps run at Release speed).
# All targets use /MD (MultiThreadedDLL) to match the Release vcpkg CRT and ABI.
set(VCPKG_TARGET_TRIPLET "x64-windows-release" CACHE STRING "vcpkg target triplet" FORCE)
set(VCPKG_APPLOCAL_DEPS OFF CACHE BOOL "Handled below against release triplet bin/" FORCE)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")
set(CMAKE_MAP_IMPORTED_CONFIG_DEBUG Release)
set(CMAKE_MAP_IMPORTED_CONFIG_RELWITHDEBINFO Release)
set(CMAKE_MAP_IMPORTED_CONFIG_MINSIZEREL Release)
project(FoxEngine VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(FOX_DEFAULT_PROJECT "${CMAKE_SOURCE_DIR}/Projects/Showcase" CACHE PATH "Default game project directory")
get_filename_component(FOX_DEFAULT_PROJECT "${FOX_DEFAULT_PROJECT}" ABSOLUTE BASE_DIR "${CMAKE_SOURCE_DIR}")
# FMOD's license forbids redistributing its SDK in this repository: install the
# "FMOD Studio API Windows" 2.04 package and point FMOD_SDK_DIR at it. Only its
# core library is used.
set(FMOD_SDK_DIR "C:/Program Files (x86)/FMOD SoundSystem/FMOD Studio API Windows" CACHE PATH
    "FMOD Studio API Windows 2.04 install directory")
if(NOT EXISTS "${FMOD_SDK_DIR}/api/core/inc/fmod.hpp")
    message(FATAL_ERROR "FMOD Studio API not found in FMOD_SDK_DIR='${FMOD_SDK_DIR}'. "
        "Install the FMOD Studio API for Windows (2.04) from https://www.fmod.com/download "
        "or pass -DFMOD_SDK_DIR=<install directory>.")
endif()
add_library(fmod SHARED IMPORTED GLOBAL)
set_target_properties(fmod PROPERTIES
    IMPORTED_CONFIGURATIONS RELEASE # what CMAKE_MAP_IMPORTED_CONFIG_* selects
    IMPORTED_IMPLIB_RELEASE "${FMOD_SDK_DIR}/api/core/lib/x64/fmod_vc.lib"
    IMPORTED_LOCATION_RELEASE "${FMOD_SDK_DIR}/api/core/lib/x64/fmod.dll"
    INTERFACE_INCLUDE_DIRECTORIES "${FMOD_SDK_DIR}/api/core/inc")
function(fox_deploy_fmod _tgt)
    add_custom_command(TARGET "${_tgt}" POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:fmod>" "$<TARGET_FILE_DIR:${_tgt}>"
        VERBATIM)
endfunction()

# vcpkg's built-in VCPKG_APPLOCAL_DEPS hardcodes /debug/bin for Debug builds, which does
# not exist under x64-windows-release. Deploy Release vcpkg DLLs from bin/ for all configs.
if(WIN32 AND DEFINED _VCPKG_INSTALLED_DIR AND DEFINED Z_VCPKG_TOOLCHAIN_DIR
         AND EXISTS "${Z_VCPKG_TOOLCHAIN_DIR}/msbuild/applocal.ps1")
    z_vcpkg_set_powershell_path()
    function(fox_deploy_runtime_deps _tgt)
        fox_deploy_fmod(${_tgt})
        add_custom_command(TARGET "${_tgt}" POST_BUILD
            COMMAND "${Z_VCPKG_POWERSHELL_PATH}" -noprofile -executionpolicy Bypass -file "${Z_VCPKG_TOOLCHAIN_DIR}/msbuild/applocal.ps1" -targetBinary "$<TARGET_FILE:${_tgt}>" -installedDir "${_VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/bin" -OutVariable out
            VERBATIM)
    endfunction()
else()
    function(fox_deploy_runtime_deps _tgt)
        fox_deploy_fmod(${_tgt})
    endfunction()
endif()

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
        Editor/src/EditorEntityOps.cpp Editor/src/EditorGizmo.cpp Editor/src/EditorUndo.cpp)
    find_package(imgui CONFIG REQUIRED)
    find_package(imguizmo CONFIG REQUIRED)
    target_include_directories(EditorUndoTests PRIVATE Editor/src)
    target_link_libraries(EditorUndoTests PRIVATE FoxEngine imgui::imgui imguizmo::imguizmo)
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

    add_executable(VehicleDashTests Tests/VehicleDashTests.cpp)
    target_link_libraries(VehicleDashTests PRIVATE FoxEngine)
    target_compile_options(VehicleDashTests PRIVATE /W4 /WX /MP)
    add_test(NAME VehicleDashTests COMMAND VehicleDashTests)
    set_tests_properties(VehicleDashTests PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")

    add_executable(PhysicsWorldTests Tests/PhysicsWorldTests.cpp)
    target_link_libraries(PhysicsWorldTests PRIVATE FoxEngine)
    target_compile_options(PhysicsWorldTests PRIVATE /W4 /WX /MP)
    add_test(NAME PhysicsWorldTests COMMAND PhysicsWorldTests)
    set_tests_properties(PhysicsWorldTests PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")

    add_executable(RacingLineTests Tests/RacingLineTests.cpp)
    target_link_libraries(RacingLineTests PRIVATE FoxEngine)
    target_compile_options(RacingLineTests PRIVATE /W4 /WX /MP)
    target_compile_definitions(RacingLineTests PRIVATE FOX_TEST_FIXTURE_ROOT="${CMAKE_SOURCE_DIR}/Tests/Fixtures")
    add_test(NAME RacingLineTests COMMAND RacingLineTests)
    set_tests_properties(RacingLineTests PROPERTIES WORKING_DIRECTORY "${FOX_DEFAULT_PROJECT}")

    add_executable(TrackNavTests Tests/TrackNavTests.cpp)
    target_link_libraries(TrackNavTests PRIVATE FoxEngine)
    target_compile_options(TrackNavTests PRIVATE /W4 /WX /MP)
    add_test(NAME TrackNavTests COMMAND TrackNavTests)

    add_executable(VehicleTests Tests/VehicleTests.cpp)
    target_link_libraries(VehicleTests PRIVATE FoxEngine)
    target_compile_options(VehicleTests PRIVATE /W4 /WX /MP)
    add_test(NAME VehicleTests COMMAND VehicleTests)
    set_tests_properties(VehicleTests PROPERTIES WORKING_DIRECTORY "${FOX_DEFAULT_PROJECT}")

    add_executable(VehicleSoundTests Tests/VehicleSoundTests.cpp)
    target_link_libraries(VehicleSoundTests PRIVATE FoxEngine)
    target_compile_options(VehicleSoundTests PRIVATE /W4 /WX /MP)
    add_test(NAME VehicleSoundTests COMMAND VehicleSoundTests)

    add_executable(MirrorTests Tests/MirrorTests.cpp)
    target_link_libraries(MirrorTests PRIVATE FoxEngine)
    target_compile_options(MirrorTests PRIVATE /W4 /WX /MP)
    add_test(NAME MirrorTests COMMAND MirrorTests)

    add_executable(OcclusionCullerTests Tests/OcclusionCullerTests.cpp)
    target_link_libraries(OcclusionCullerTests PRIVATE FoxEngine)
    target_compile_options(OcclusionCullerTests PRIVATE /W4 /WX /MP)
    add_test(NAME OcclusionCullerTests COMMAND OcclusionCullerTests)

    add_executable(MeshInstancingTests Tests/MeshInstancingTests.cpp)
    target_link_libraries(MeshInstancingTests PRIVATE FoxEngine)
    target_compile_options(MeshInstancingTests PRIVATE /W4 /WX /MP)
    add_test(NAME MeshInstancingTests COMMAND MeshInstancingTests)

    add_executable(InputManagerTests Tests/InputManagerTests.cpp)
    target_link_libraries(InputManagerTests PRIVATE FoxEngine)
    target_compile_options(InputManagerTests PRIVATE /W4 /WX /MP)
    add_test(NAME InputManagerTests COMMAND InputManagerTests)

    add_executable(UiTests Tests/UiTests.cpp)
    target_link_libraries(UiTests PRIVATE FoxEngine)
    target_compile_options(UiTests PRIVATE /W4 /WX /MP)
    add_test(NAME UiTests COMMAND UiTests)
    add_test(NAME UiScriptTests COMMAND FoxProject --project "${CMAKE_SOURCE_DIR}/Tests/Fixtures/UiProject" test)

    # The LuaLS reference is generated from the bindings; fail when it drifts.
    add_test(NAME LuaApiStubs COMMAND FoxProject api --check)
    add_test(NAME ShowcaseProject COMMAND FoxProject --project "${FOX_DEFAULT_PROJECT}" check)
    add_test(NAME ShowcaseScriptTests COMMAND FoxProject --project "${FOX_DEFAULT_PROJECT}" test)
    # Each broken actor placement in the fixture must surface as exactly one error.
    add_test(NAME ActorPlacementCheck
        COMMAND FoxProject --project "${CMAKE_SOURCE_DIR}/Tests/Fixtures/ActorCheckProject" check)
    set_tests_properties(ActorPlacementCheck PROPERTIES PASS_REGULAR_EXPRESSION "check: 7 error\\(s\\), 0 warning\\(s\\)")
    foreach(_test_tgt IN ITEMS LevelAssetTests EditorCameraTests EditorUndoTests EditorMcpTests PhysicsWorldTests VehicleTests VehicleSoundTests MirrorTests OcclusionCullerTests MeshInstancingTests VehicleDashTests InputManagerTests TrackNavTests RacingLineTests UiTests)
        fox_deploy_runtime_deps(${_test_tgt})
    endforeach()
endif()
