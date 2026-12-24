cmake_minimum_required(VERSION 3.20)

# Force Release vcpkg packages across all build configurations (fast Debug builds
# with unoptimized engine code + full PDBs while third-party deps run at Release speed).
# All targets use /MD (MultiThreadedDLL) to match the Release vcpkg CRT and ABI.
if(CMAKE_HOST_WIN32)
    set(VCPKG_TARGET_TRIPLET "x64-windows-release" CACHE STRING "vcpkg target triplet" FORCE)
else()
    set(VCPKG_TARGET_TRIPLET "x64-linux-release" CACHE STRING "vcpkg target triplet" FORCE)
endif()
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
# AMD's signed FSR libraries (ThirdParty/fsr/README.md), too large for the repository.
if(WIN32)
    function(fox_download_fsr _name _hash)
        set(_file "${CMAKE_BINARY_DIR}/fsr-2.4.0/${_name}")
        if(EXISTS "${_file}")
            file(SHA256 "${_file}" _actual)
        endif()
        if(NOT "${_actual}" STREQUAL "${_hash}")
            message(STATUS "Downloading ${_name}")
            file(DOWNLOAD "https://raw.githubusercontent.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/v2.4.0/Kits/FidelityFX/signedbin/${_name}"
                "${_file}" STATUS _status)
            file(SHA256 "${_file}" _actual)
            if(NOT "${_actual}" STREQUAL "${_hash}")
                file(REMOVE "${_file}")
                message(WARNING "${_name}: download failed (${_status}); FSR will be unavailable on Vulkan")
                return()
            endif()
        endif()
        set(FOX_FSR_LIBRARIES ${FOX_FSR_LIBRARIES} "${_file}" PARENT_SCOPE)
    endfunction()
    fox_download_fsr(amd_fidelityfx_loader_vk.dll 38a56a01fb3565c0757d9f5c1e4e69de4b65e5f2e5769b323b200dc1f142bab9)
    fox_download_fsr(amd_fidelityfx_upscaler_vk.dll 4a7e895af6e0b615d40a84d59eb8c2b1054ad91cdd0c739567940270d51bdab7)
endif()

# vcpkg's built-in VCPKG_APPLOCAL_DEPS hardcodes /debug/bin for Debug builds, which does
# not exist under x64-windows-release. Deploy Release vcpkg DLLs from bin/ for all configs.
if(WIN32 AND DEFINED _VCPKG_INSTALLED_DIR AND DEFINED Z_VCPKG_TOOLCHAIN_DIR
         AND EXISTS "${Z_VCPKG_TOOLCHAIN_DIR}/msbuild/applocal.ps1")
    z_vcpkg_set_powershell_path()
    function(fox_deploy_dlls _tgt)
        add_custom_command(TARGET "${_tgt}" POST_BUILD
            COMMAND "${Z_VCPKG_POWERSHELL_PATH}" -noprofile -executionpolicy Bypass -file "${Z_VCPKG_TOOLCHAIN_DIR}/msbuild/applocal.ps1" -targetBinary "$<TARGET_FILE:${_tgt}>" -installedDir "${_VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/bin" -OutVariable out
            VERBATIM)
        # Slang loads its SPIR-V optimizer at run time, so import scanning does not find it.
        add_custom_command(TARGET "${_tgt}" POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${_VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/bin/slang-glslang.dll" "$<TARGET_FILE_DIR:${_tgt}>"
            VERBATIM)
        foreach(_library IN LISTS FOX_FSR_LIBRARIES)
            add_custom_command(TARGET "${_tgt}" POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_library}" "$<TARGET_FILE_DIR:${_tgt}>"
                VERBATIM)
        endforeach()
        foreach(_sdk IN ITEMS FMOD::fmod Steam::api)
            if(TARGET ${_sdk})
                add_custom_command(TARGET "${_tgt}" POST_BUILD
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:${_sdk}>" "$<TARGET_FILE_DIR:${_tgt}>"
                    VERBATIM)
            endif()
        endforeach()
    endfunction()
else()
    function(fox_deploy_dlls _tgt)
    endfunction()
endif()

# Warnings as errors for every target, UTF-8 narrow strings for executables.
function(fox_compile_options _tgt)
    get_target_property(_type ${_tgt} TYPE)
    if(WIN32 AND _type STREQUAL "EXECUTABLE")
        target_sources(${_tgt} PRIVATE "${CMAKE_SOURCE_DIR}/Engine/Fox.exe.manifest")
    endif()
    if(MSVC)
        target_compile_options(${_tgt} PRIVATE /W4 /WX /utf-8 $<$<CXX_COMPILER_ID:MSVC>:/MP>)
    else()
        target_compile_options(${_tgt} PRIVATE -Wall -Wextra -Werror)
    endif()
    # `D3D11_SUBRESOURCE_DATA data = { pointer };` deliberately zeroes the rest.
    target_compile_options(${_tgt} PRIVATE $<$<CXX_COMPILER_ID:Clang,GNU>:-Wno-missing-field-initializers>)
endfunction()

add_subdirectory(Engine)
add_subdirectory(Player)
add_subdirectory(Editor)
add_subdirectory(Tools/FoxCook)
add_subdirectory(Tools/FoxProject)

include(CTest)
if(BUILD_TESTING)
    add_executable(PhysicsWorldTests Tests/PhysicsWorldTests.cpp)
    target_link_libraries(PhysicsWorldTests PRIVATE FoxCore)
    fox_compile_options(PhysicsWorldTests)
    add_test(NAME PhysicsWorldTests COMMAND PhysicsWorldTests)
    set_tests_properties(PhysicsWorldTests PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")

    add_executable(VehicleTests Tests/VehicleTests.cpp)
    target_link_libraries(VehicleTests PRIVATE FoxCore)
    fox_compile_options(VehicleTests)
    add_test(NAME VehicleTests COMMAND VehicleTests)
    set_tests_properties(VehicleTests PROPERTIES WORKING_DIRECTORY "${FOX_DEFAULT_PROJECT}")

    add_executable(AudioPlacementTests Tests/AudioPlacementTests.cpp)
    target_link_libraries(AudioPlacementTests PRIVATE FoxCore)
    fox_compile_options(AudioPlacementTests)
    add_test(NAME AudioPlacementTests COMMAND AudioPlacementTests)

    add_executable(RenderGraphTests Tests/RenderGraphTests.cpp)
    target_link_libraries(RenderGraphTests PRIVATE FoxCore)
    fox_compile_options(RenderGraphTests)
    add_test(NAME RenderGraphTests COMMAND RenderGraphTests)

    add_executable(ImageFileTests Tests/ImageFileTests.cpp)
    target_link_libraries(ImageFileTests PRIVATE FoxCore)
    fox_compile_options(ImageFileTests)
    add_test(NAME ImageFileTests COMMAND ImageFileTests)
    set_tests_properties(ImageFileTests PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")

    add_executable(EditorSystemMonitorTests Tests/EditorSystemMonitorTests.cpp
        Editor/src/EditorSystemMonitor.cpp Editor/src/EditorSystemProbeLinux.cpp Editor/src/EditorSystemProbeWindows.cpp)
    target_include_directories(EditorSystemMonitorTests PRIVATE Editor/src)
    target_link_libraries(EditorSystemMonitorTests PRIVATE FoxCore $<$<PLATFORM_ID:Windows>:dxgi>)
    fox_compile_options(EditorSystemMonitorTests)
    add_test(NAME EditorSystemMonitorTests COMMAND EditorSystemMonitorTests)
    set_tests_properties(EditorSystemMonitorTests PROPERTIES RUN_SERIAL TRUE)

    find_package(Threads REQUIRED)
    add_executable(EditorMcpTests Tests/EditorMcpTests.cpp
        Editor/src/EditorMcpHttp.cpp Editor/src/EditorMcpProtocol.cpp)
    target_include_directories(EditorMcpTests PRIVATE Editor/src)
    target_link_libraries(EditorMcpTests PRIVATE FoxCore Threads::Threads $<$<PLATFORM_ID:Windows>:ws2_32>)
    fox_compile_options(EditorMcpTests)
    add_test(NAME EditorMcpTests COMMAND EditorMcpTests)

    foreach(_test_tgt IN ITEMS PhysicsWorldTests VehicleTests)
        fox_deploy_dlls(${_test_tgt})
    endforeach()
endif()

if(BUILD_TESTING)
    add_executable(LevelAssetTests Tests/LevelAssetTests.cpp)
    target_link_libraries(LevelAssetTests PRIVATE FoxEngine)
    fox_compile_options(LevelAssetTests)
    target_compile_definitions(LevelAssetTests PRIVATE FOX_TEST_FIXTURE_ROOT="${CMAKE_SOURCE_DIR}/Tests/Fixtures")
    add_test(NAME LevelAssetTests COMMAND LevelAssetTests)
    set_tests_properties(LevelAssetTests PROPERTIES WORKING_DIRECTORY "${FOX_DEFAULT_PROJECT}")

    add_executable(EditorCameraTests Tests/EditorCameraTests.cpp Editor/src/EditorCamera.cpp)
    target_include_directories(EditorCameraTests PRIVATE Editor/src)
    target_link_libraries(EditorCameraTests PRIVATE FoxEngine)
    fox_compile_options(EditorCameraTests)
    add_test(NAME EditorCameraTests COMMAND EditorCameraTests)
    set_tests_properties(EditorCameraTests PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")

    add_executable(EditorUndoTests Tests/EditorUndoTests.cpp
        Editor/src/EditorEntityOps.cpp Editor/src/EditorGizmo.cpp Editor/src/EditorUndo.cpp)
    find_package(imguizmo CONFIG REQUIRED)
    target_include_directories(EditorUndoTests PRIVATE Editor/src)
    target_link_libraries(EditorUndoTests PRIVATE FoxEngine imguizmo::imguizmo)
    fox_compile_options(EditorUndoTests)
    add_test(NAME EditorUndoTests COMMAND EditorUndoTests)
    set_tests_properties(EditorUndoTests PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")

    add_executable(VehicleSoundTests Tests/VehicleSoundTests.cpp)
    target_link_libraries(VehicleSoundTests PRIVATE FoxEngine)
    fox_compile_options(VehicleSoundTests)
    add_test(NAME VehicleSoundTests COMMAND VehicleSoundTests)

    add_executable(RhiTests Tests/RhiTests.cpp)
    target_link_libraries(RhiTests PRIVATE FoxEngine)
    fox_compile_options(RhiTests)
    add_test(NAME RhiVulkanTests COMMAND RhiTests vulkan)
    set_tests_properties(RhiVulkanTests PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" SKIP_REGULAR_EXPRESSION "RhiTests skipped")
    if(WIN32)
        add_test(NAME RhiD3D11Tests COMMAND RhiTests)
        set_tests_properties(RhiD3D11Tests PROPERTIES SKIP_REGULAR_EXPRESSION "RhiTests skipped")
    endif()

    add_executable(MirrorTests Tests/MirrorTests.cpp)
    target_link_libraries(MirrorTests PRIVATE FoxEngine)
    fox_compile_options(MirrorTests)
    add_test(NAME MirrorTests COMMAND MirrorTests)

    add_executable(InputManagerTests Tests/InputManagerTests.cpp)
    target_link_libraries(InputManagerTests PRIVATE FoxEngine)
    fox_compile_options(InputManagerTests)
    add_test(NAME InputManagerTests COMMAND InputManagerTests)

    if(WIN32) # compares with FXC
    # Vulkan shaders: every permutation as validated SPIR-V with the D3D11 buffer layouts.
    find_package(SPIRV-Tools CONFIG REQUIRED)
    find_package(slang CONFIG REQUIRED)
    add_executable(ShaderSpirvTests Tests/ShaderSpirvTests.cpp)
    target_link_libraries(ShaderSpirvTests PRIVATE FoxEngine SPIRV-Tools-static)
    fox_compile_options(ShaderSpirvTests)
    add_test(NAME ShaderSpirvTests COMMAND ShaderSpirvTests)
    endif()

    # The LuaLS reference is generated from the bindings; fail when it drifts.
    add_test(NAME LuaApiStubs COMMAND FoxProject api --check)
    add_test(NAME ShowcaseProject COMMAND FoxProject --project "${FOX_DEFAULT_PROJECT}" check)
    add_test(NAME ShowcaseScriptTests COMMAND FoxProject --project "${FOX_DEFAULT_PROJECT}" test)
    # Each broken placement and script path in the fixture must surface as exactly one error.
    add_test(NAME ActorPlacementCheck
        COMMAND FoxProject --project "${CMAKE_SOURCE_DIR}/Tests/Fixtures/ActorCheckProject" check)
    set_tests_properties(ActorPlacementCheck PROPERTIES PASS_REGULAR_EXPRESSION "check: 9 error\\(s\\), 0 warning\\(s\\)")
    # Render reference views and compare them; see Tests/RenderParity.cmake.
    function(fox_add_render_test _name _rhi _project _spec _goldens _driver)
        add_test(NAME ${_name} COMMAND ${CMAKE_COMMAND}
            -DPLAYER=$<TARGET_FILE:Player> -DFOXPROJECT=$<TARGET_FILE:FoxProject> -DRHI=${_rhi}
            -DPROJECT=${_project} -DSPEC=${CMAKE_SOURCE_DIR}/Tests/Captures/${_spec} -DGOLDENS=${_goldens}
            -DOUTPUT=${CMAKE_BINARY_DIR}/${_name} -DDRIVER=${_driver}
            -P ${CMAKE_SOURCE_DIR}/Tests/RenderParity.cmake)
        set_tests_properties(${_name} PROPERTIES RUN_SERIAL TRUE TIMEOUT 1800
            SKIP_REGULAR_EXPRESSION "no reference images")
    endfunction()
    if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
        # Every feature; needs a GPU, all sample assets and references recorded on this machine.
        # MSVC only: vehicle physics rounds differently under other compilers, which moves the cars.
        fox_add_render_test(RenderParity d3d11 "${FOX_DEFAULT_PROJECT}" parity.json "${FOX_DEFAULT_PROJECT}/Cache/Goldens/d3d11" "")
        fox_add_render_test(RenderParityVulkan vulkan "${FOX_DEFAULT_PROJECT}" parity.json "${FOX_DEFAULT_PROJECT}/Cache/Goldens/vulkan" "")
    elseif(NOT WIN32)
        # Scenes with few assets, on Mesa's CPU driver, with references in the repository.
        fox_add_render_test(RenderLavapipe vulkan "${FOX_DEFAULT_PROJECT}" lavapipe.json "${CMAKE_SOURCE_DIR}/Tests/Captures/lavapipe" "*lvp*")
    endif()
    foreach(_test_tgt IN ITEMS LevelAssetTests EditorCameraTests EditorUndoTests VehicleSoundTests InputManagerTests RhiTests ShaderSpirvTests)
        if(TARGET ${_test_tgt})
            fox_deploy_dlls(${_test_tgt})
        endif()
    endforeach()
endif()
