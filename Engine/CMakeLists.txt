option(BUILD_SHARED_LIBS "Build shared libraries" ON)

find_package(nlohmann_json CONFIG REQUIRED)
find_package(directxmath CONFIG REQUIRED)
find_package(Jolt CONFIG REQUIRED)

# FoxCore: everything that needs neither a window nor a GPU (project files, levels,
# physics, vehicles). Builds on Windows and Linux; must not include FoxEngine headers.
file(GLOB_RECURSE PHYSICS_SOURCES "src/Physics/*.cpp")
set(CORE_SOURCES
    ${PHYSICS_SOURCES}
    src/Audio/AudioClip.cpp
    src/Core/Clock.cpp
    src/Core/GraphicsSettings.cpp
    src/Core/Logger.cpp
    src/Core/Project.cpp
    src/Core/ProjectRoot.cpp
    src/Input/KeyNames.cpp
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

add_library(FoxCore STATIC ${CORE_SOURCES})
target_include_directories(FoxCore PUBLIC include PRIVATE src)
target_link_libraries(FoxCore PUBLIC nlohmann_json::nlohmann_json Microsoft::DirectXMath)
# Jolt stays private: only Physics/PhysicsWorld.cpp includes its headers.
target_link_libraries(FoxCore PRIVATE Jolt::Jolt)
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

if(NOT WIN32)
    return()
endif()

# FoxEngine: the renderer, windowing, audio output, scripting and the scene runtime.
file(GLOB_RECURSE ENGINE_SOURCES "src/*.cpp")
list(REMOVE_ITEM ENGINE_SOURCES ${CORE_SOURCES})

add_library(FoxEngine STATIC ${ENGINE_SOURCES})

target_include_directories(FoxEngine PRIVATE src)
target_include_directories(FoxEngine SYSTEM PUBLIC ${CMAKE_SOURCE_DIR}/ThirdParty/fsr3/include)

find_package(assimp CONFIG REQUIRED)
find_package(imgui CONFIG REQUIRED)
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
    d3d11.lib
    dxgi.lib
    xaudio2.lib
    d3dcompiler.lib
    dxguid.lib
    assimp::assimp
    imgui::imgui
    SDL3::SDL3
    Microsoft::DirectXTex
    ${CMAKE_SOURCE_DIR}/ThirdParty/fsr3/lib/ffx_fsr3upscaler_x64.lib
    ${CMAKE_SOURCE_DIR}/ThirdParty/fsr3/lib/ffx_backend_dx11_x64.lib
)

target_link_libraries(FoxEngine PRIVATE zstd::libzstd)
# glTF import (cgltf, header-only) and MikkTSpace tangents stay private to Renderer/GltfImport.cpp.
target_include_directories(FoxEngine PRIVATE ${CGLTF_INCLUDE_DIR})
target_link_libraries(FoxEngine PRIVATE mikktspace::mikktspace)
# Slang stays private: only Renderer/SpirvCompiler.cpp includes its headers.
target_link_libraries(FoxEngine PRIVATE slang::slang)
# Lua and sol2 stay private as well: only Engine/src/Scripting includes them.
target_include_directories(FoxEngine PRIVATE ${LUA_INCLUDE_DIR})
target_link_libraries(FoxEngine PRIVATE ${LUA_LIBRARIES} sol2::sol2)
target_compile_definitions(FoxEngine PRIVATE SOL_ALL_SAFETIES_ON=1)

fox_compile_options(FoxEngine)
target_compile_options(FoxEngine PRIVATE /bigobj) # sol2 binding units exceed the default COFF section limit
