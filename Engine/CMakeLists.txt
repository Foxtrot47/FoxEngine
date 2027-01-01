option(BUILD_SHARED_LIBS "Build shared libraries" ON)

find_package(nlohmann_json CONFIG REQUIRED)
find_package(directxmath CONFIG REQUIRED)
find_package(Jolt CONFIG REQUIRED)

# FoxCore: everything that needs neither a window nor a GPU (project files, levels,
# physics, vehicles). Builds on Windows and Linux; must not include FoxEngine headers.
file(GLOB_RECURSE PHYSICS_SOURCES "src/Physics/*.cpp")
file(GLOB AI_SOURCES "src/AI/*.cpp")
set(CORE_SOURCES
    ${PHYSICS_SOURCES}
    ${AI_SOURCES}
    src/Assets/ImageFile.cpp
    src/Audio/AudioClip.cpp
    src/Audio/SoundTree.cpp
    src/Audio/VehicleSoundDesc.cpp
    src/Core/CacheFile.cpp
    src/Core/Clock.cpp
    src/Core/GraphicsSettings.cpp
    src/Core/Logger.cpp
    src/Core/Project.cpp
    src/Core/ProjectRoot.cpp
    src/Input/KeyNames.cpp
    src/Input/SteamInputManifest.cpp
    src/RHI/GeometryPool.cpp
    src/RHI/RenderGraph.cpp
    src/RHI/Rhi.cpp
    src/Scene/ActorTypes.cpp
    src/Scene/Entity.cpp
    src/Scene/LevelAssetLoader.cpp
    src/Scene/LevelDependencyPlan.cpp
    src/Scene/LevelWorld.cpp
    src/Scene/Scene.cpp
    src/Scene/SceneLoader.cpp
    src/Scene/SceneSaver.cpp
    src/Scene/TransformComponent.cpp
)
list(TRANSFORM CORE_SOURCES PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/" REGEX "^src/")

add_library(FoxCore SHARED ${CORE_SOURCES})
target_include_directories(FoxCore PUBLIC include PRIVATE src)
target_link_libraries(FoxCore PUBLIC nlohmann_json::nlohmann_json Microsoft::DirectXMath)
# Jolt stays private: only Physics/PhysicsWorld.cpp includes its headers.
target_link_libraries(FoxCore PRIVATE Jolt::Jolt)
# stb stays private too: only Assets/ImageFile.cpp includes it.
find_package(Stb REQUIRED)
target_include_directories(FoxCore SYSTEM PRIVATE ${Stb_INCLUDE_DIR})
target_compile_definitions(FoxCore
    PRIVATE
        FOX_ENGINE_ROOT="${CMAKE_SOURCE_DIR}"
        FOX_DEFAULT_PROJECT="${FOX_DEFAULT_PROJECT}"
        # The Release Jolt package is compiled with NDEBUG. JPH_NO_DEBUG keeps Debug builds
        # from enabling JPH_DEBUG / JPH_ENABLE_ASSERTS and tripping RegisterTypes() ABI checks.
        JPH_NO_DEBUG
        $<$<PLATFORM_ID:Windows>:JPH_FLOATING_POINT_EXCEPTIONS_ENABLED>
    PUBLIC
        $<$<PLATFORM_ID:Windows>:UNICODE>
        $<$<PLATFORM_ID:Windows>:_UNICODE>
        $<$<PLATFORM_ID:Windows>:NOMINMAX>
        $<$<CONFIG:Debug>:SE_DEBUG>
        $<$<CONFIG:Release>:SE_RELEASE>
        $<$<CONFIG:RelWithDebInfo>:SE_PROFILE>
)
fox_compile_options(FoxCore)
if(MSVC)
    # Jolt is also built with AVX2; compile the file that includes its headers the same way
    # so inlined math matches the library's code paths. Elsewhere its target adds the flags.
    set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/src/Physics/PhysicsWorld.cpp" PROPERTIES COMPILE_OPTIONS "/arch:AVX2")
else()
    # DirectXMath's sal.h defines macros (__valid, ...) that break <chrono> when it comes later.
    target_compile_options(FoxCore PUBLIC "SHELL:-include chrono")
endif()

# FoxEngine: the renderer, windowing, audio output, scripting and the scene runtime.
file(GLOB_RECURSE ENGINE_SOURCES "src/*.cpp")
list(REMOVE_ITEM ENGINE_SOURCES ${CORE_SOURCES})

# FSR: AMD's signed libraries on Windows, FSR 3.1 from their published source elsewhere.
if(WIN32)
    option(FOX_FSR_SOURCE "Build FSR 3.1 from source instead of using AMD's signed libraries" OFF)
else()
    set(FOX_FSR_SOURCE ON)
endif()
if(FOX_FSR_SOURCE)
    list(REMOVE_ITEM ENGINE_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/Renderer/FSRBackendVulkan.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/RHI/Vulkan/FrameGenerationFsr.cpp")
    set(_fsr ${CMAKE_SOURCE_DIR}/ThirdParty/fsr)
    # Objects, not an archive: it calls back into FSRShaders.cpp, and linkers read archives once.
    add_library(fox_fsr3 OBJECT
        ${_fsr}/api/internal/ffx_assert.cpp
        ${_fsr}/api/internal/ffx_message.cpp
        ${_fsr}/api/internal/ffx_object_management.cpp
        ${_fsr}/backend/vk/ffx_vk.cpp
        ${_fsr}/upscalers/fsr3/internal/ffx_fsr3upscaler.cpp)
    target_compile_features(fox_fsr3 PRIVATE cxx_std_20)
    set_source_files_properties(src/Renderer/FSRBackendSource.cpp src/Renderer/FSRShaders.cpp PROPERTIES
        COMPILE_OPTIONS "$<IF:$<CXX_COMPILER_FRONTEND_VARIANT:MSVC>,/std:c++20,-std=c++20>") # AMD's headers need it
    target_include_directories(fox_fsr3 PRIVATE ${_fsr}/foxengine)
    if(MSVC)
        target_compile_options(fox_fsr3 PRIVATE /w)
    else()
        target_compile_options(fox_fsr3 PRIVATE -w "SHELL:-include ${_fsr}/foxengine/compat.h")
    endif()
else()
    list(REMOVE_ITEM ENGINE_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/src/Renderer/FSRBackendSource.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/src/Renderer/FSRShaders.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/RHI/Vulkan/FrameGenerationNull.cpp")
endif()

# NRD denoises the ray-traced effects. NVIDIA's licence allows games to ship it as object code only, so it is
# downloaded, never in the repository, and its shaders are embedded in the library.
option(FOX_NRD "Download and link NVIDIA NRD (its licence applies to the games you ship)" ON)
if(FOX_NRD)
    include(FetchContent)
    set(NRD_STATIC_LIBRARY ON)
    set(NRD_EMBEDS_DXIL_SHADERS OFF)
    set(NRD_EMBEDS_DXBC_SHADERS OFF)
    set(NRD_SUPPORTS_QUAD_INTRINSICS OFF) # needs an optional Vulkan extension
    set(SHADERMAKE_FIND_FXC OFF)
    set(SHADERMAKE_FIND_DXC_VK OFF) # finds the Windows SDK's dxc, which cannot write SPIR-V
    FetchContent_Declare(nrd # 4.18.1
        URL https://github.com/NVIDIA-RTX/NRD/archive/8f54396289a53da32c52e979c9d87ea596d25503.tar.gz
        URL_HASH SHA256=25510cb50b86989acb57b190aec89591745f2b5e7a9ab45aa09eeac11cbc356d
        DOWNLOAD_EXTRACT_TIMESTAMP OFF
        EXCLUDE_FROM_ALL)
    FetchContent_MakeAvailable(nrd)
    if(MSVC)
        target_compile_options(NRD PRIVATE -mssse3) # NRD sets it for clang++ only
    endif()
    set(FOX_NRD_LICENSE "${nrd_SOURCE_DIR}/LICENSE.txt" CACHE INTERNAL "")
    list(REMOVE_ITEM ENGINE_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/Renderer/DenoiserNull.cpp")
else()
    unset(FOX_NRD_LICENSE CACHE)
    list(REMOVE_ITEM ENGINE_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/Renderer/DenoiserNrd.cpp")
endif()

# Sound output. The FMOD Engine SDK is proprietary and must not be redistributed with an
# engine, so it is never in the repository; without it the build falls back to silence.
set(FOX_FMOD_ROOT "C:/Program Files (x86)/FMOD SoundSystem/FMOD Studio API Windows" CACHE PATH
    "FMOD Engine SDK directory (holds api/core)")
set(FOX_AUDIO auto CACHE STRING "Audio backend: fmod (needs FOX_FMOD_ROOT), null (silent), or auto (fmod when the SDK is found)")
set_property(CACHE FOX_AUDIO PROPERTY STRINGS auto fmod null)
if(EXISTS "${FOX_FMOD_ROOT}/api/core/inc/fmod.hpp" AND EXISTS "${FOX_FMOD_ROOT}/api/core/lib/x64/fmod.dll")
    set(_fox_fmod_found TRUE)
else()
    set(_fox_fmod_found FALSE)
endif()
set(_fox_audio "${FOX_AUDIO}")
if(_fox_audio STREQUAL "auto")
    if(_fox_fmod_found)
        set(_fox_audio fmod)
    else()
        set(_fox_audio null)
    endif()
endif()
if(_fox_audio STREQUAL "fmod")
    if(NOT _fox_fmod_found)
        message(FATAL_ERROR "FOX_AUDIO=fmod: no FMOD Engine SDK in FOX_FMOD_ROOT (${FOX_FMOD_ROOT})")
    endif()
    add_library(FMOD::fmod SHARED IMPORTED GLOBAL)
    set_target_properties(FMOD::fmod PROPERTIES
        IMPORTED_CONFIGURATIONS RELEASE # every configuration maps to Release imports
        IMPORTED_LOCATION_RELEASE "${FOX_FMOD_ROOT}/api/core/lib/x64/fmod.dll"
        IMPORTED_IMPLIB_RELEASE "${FOX_FMOD_ROOT}/api/core/lib/x64/fmod_vc.lib"
        INTERFACE_INCLUDE_DIRECTORIES "${FOX_FMOD_ROOT}/api/core/inc")
    list(REMOVE_ITEM ENGINE_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/Audio/AudioDeviceNull.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/Audio/VehicleSoundNull.cpp")
elseif(_fox_audio STREQUAL "null")
    list(REMOVE_ITEM ENGINE_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/Audio/AudioDeviceFmod.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/Audio/VehicleSoundFmod.cpp")
else()
    message(FATAL_ERROR "FOX_AUDIO must be auto, fmod or null, not '${FOX_AUDIO}'")
endif()
message(STATUS "Audio backend: ${_fox_audio}")

# Steam Input for projects with a Steam app ID. The Steamworks SDK is proprietary, so it is
# never in the repository; a game may ship its redistributable library.
set(FOX_STEAMWORKS_ROOT "" CACHE PATH "Steamworks SDK directory (holds public/steam); empty builds without Steam")
if(FOX_STEAMWORKS_ROOT)
    if(NOT EXISTS "${FOX_STEAMWORKS_ROOT}/public/steam/isteaminput.h")
        message(FATAL_ERROR "FOX_STEAMWORKS_ROOT: no Steamworks SDK in ${FOX_STEAMWORKS_ROOT}")
    endif()
    add_library(Steam::api SHARED IMPORTED GLOBAL)
    set_target_properties(Steam::api PROPERTIES
        IMPORTED_CONFIGURATIONS RELEASE # every configuration maps to Release imports
        INTERFACE_INCLUDE_DIRECTORIES "${FOX_STEAMWORKS_ROOT}/public")
    if(WIN32)
        set_target_properties(Steam::api PROPERTIES
            IMPORTED_LOCATION_RELEASE "${FOX_STEAMWORKS_ROOT}/redistributable_bin/win64/steam_api64.dll"
            IMPORTED_IMPLIB_RELEASE "${FOX_STEAMWORKS_ROOT}/redistributable_bin/win64/steam_api64.lib")
    else()
        set_target_properties(Steam::api PROPERTIES
            IMPORTED_LOCATION_RELEASE "${FOX_STEAMWORKS_ROOT}/redistributable_bin/linux64/libsteam_api.so")
    endif()
endif()

add_library(FoxEngine SHARED ${ENGINE_SOURCES})
if(NOT WIN32)
    # The staged player rewrites this entry (Player/StageLinux.cmake), so it must exist.
    set_target_properties(FoxCore FoxEngine PROPERTIES BUILD_RPATH "$ORIGIN")
endif()

target_include_directories(FoxEngine PRIVATE src)
target_include_directories(FoxEngine SYSTEM PRIVATE ${CMAKE_SOURCE_DIR}/ThirdParty/fsr)

find_package(assimp CONFIG REQUIRED)
find_package(Freetype REQUIRED)
find_package(imgui CONFIG REQUIRED)
find_package(VulkanMemoryAllocator CONFIG REQUIRED)
find_package(directxtex CONFIG REQUIRED)
find_package(zstd CONFIG REQUIRED)
find_package(Lua REQUIRED)
find_package(sol2 CONFIG REQUIRED)
find_package(mikktspace CONFIG REQUIRED)
find_package(SDL3 CONFIG REQUIRED)
find_package(slang CONFIG REQUIRED)
find_path(CGLTF_INCLUDE_DIR cgltf.h REQUIRED)

target_link_libraries(FoxEngine PUBLIC
    FoxCore
    assimp::assimp
    SDL3::SDL3
    Microsoft::DirectXTex
)

target_link_libraries(FoxEngine PRIVATE zstd::libzstd)
# Dear ImGui draws the editor only: RHI/Vulkan carries its backend, games use Engine/UI.
target_link_libraries(FoxEngine PRIVATE imgui::imgui)
# FreeType stays private to UI/UiFont.cpp.
target_link_libraries(FoxEngine PRIVATE Freetype::Freetype)
if(TARGET FMOD::fmod)
    target_link_libraries(FoxEngine PRIVATE FMOD::fmod)
endif()
if(TARGET Steam::api)
    target_compile_definitions(FoxEngine PRIVATE FOX_STEAMWORKS)
    target_link_libraries(FoxEngine PRIVATE Steam::api)
endif()
# glTF import (cgltf, header-only) and MikkTSpace tangents stay private to Renderer/GltfImport.cpp.
target_include_directories(FoxEngine PRIVATE ${CGLTF_INCLUDE_DIR})
target_link_libraries(FoxEngine PRIVATE mikktspace::mikktspace)
# Slang stays private: only Renderer/SpirvCompiler.cpp includes its headers.
target_link_libraries(FoxEngine PRIVATE slang::slang)
# Vulkan and its allocator stay private: only RHI/Vulkan includes them.
target_link_libraries(FoxEngine PRIVATE Vulkan::Vulkan GPUOpen::VulkanMemoryAllocator)
if(FOX_NRD)
    target_link_libraries(FoxEngine PRIVATE NRD)
endif()
if(FOX_FSR_SOURCE)
    target_link_libraries(fox_fsr3 PRIVATE Vulkan::Vulkan)
    target_link_libraries(FoxEngine PRIVATE fox_fsr3)
endif()
if(WIN32)
    set(_fox_vulkan_layers "bin")
else()
    set(_fox_vulkan_layers "share/vulkan/explicit_layer.d")
endif()
target_compile_definitions(FoxEngine PRIVATE
    FOX_VULKAN_LAYER_PATH="${_VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/${_fox_vulkan_layers}")
# What the binding files need, in the engine and in game modules. No public header but Engine/Scripting/Sol.h,
# ScriptApi.h and ScriptContext.h includes Lua or sol2.
add_library(FoxScripting INTERFACE)
target_include_directories(FoxScripting SYSTEM INTERFACE ${LUA_INCLUDE_DIR})
target_link_libraries(FoxScripting INTERFACE sol2::sol2)
target_compile_definitions(FoxScripting INTERFACE SOL_ALL_SAFETIES_ON=1)
if(WIN32)
    target_link_libraries(FoxScripting INTERFACE lua)
endif()
target_link_libraries(FoxEngine PRIVATE FoxScripting)
# One Lua for FoxEngine and every game module that shares its lua_State. On Linux modules take its symbols
# from the FoxEngine library: linking the archive again would make a second Lua.
get_target_property(_lua_type lua TYPE)
if(WIN32 AND NOT _lua_type STREQUAL "SHARED_LIBRARY")
    message(FATAL_ERROR "Lua must be a DLL: FoxEngine and game modules share one lua_State")
elseif(NOT WIN32 AND NOT _lua_type STREQUAL "STATIC_LIBRARY")
    message(FATAL_ERROR "Lua must be a static library: FoxEngine exports it whole to game modules")
endif()
if(NOT WIN32)
    target_link_libraries(FoxEngine PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,lua>")
endif()

fox_compile_options(FoxEngine)
if(MSVC)
    target_compile_options(FoxEngine PRIVATE /bigobj) # sol2 binding units exceed the default COFF section limit
endif()
# Once, for every program: they all run from this directory. Last, when the SDK targets exist.
fox_deploy_dlls(FoxEngine)
