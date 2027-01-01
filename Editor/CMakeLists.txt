file(GLOB_RECURSE EDITOR_SOURCES "src/*.cpp")

add_executable(Editor WIN32 ${EDITOR_SOURCES})

# Dear ImGui is the editor's UI only; games draw through Engine/UI.
find_package(imgui CONFIG REQUIRED)
find_package(imguizmo CONFIG REQUIRED)

target_link_libraries(Editor PRIVATE FoxEngine imgui::imgui imguizmo::imguizmo $<$<PLATFORM_ID:Windows>:ws2_32> $<$<PLATFORM_ID:Windows>:dxgi>)

fox_compile_options(Editor)
# Tools > Build and Reload C++ builds the game's module of this configuration.
target_compile_definitions(Editor PRIVATE FOX_CMAKE="${CMAKE_COMMAND}"
    FOX_BUILD_MODULE="${CMAKE_BINARY_DIR}/BuildModule.cmake" FOX_CONFIG="$<CONFIG>")

set_target_properties(Editor PROPERTIES
    OUTPUT_NAME "FoxEditor"
    VS_DEBUGGER_WORKING_DIRECTORY "${FOX_DEFAULT_PROJECT}"
)
