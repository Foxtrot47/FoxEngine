file(GLOB FOXPROJECT_SOURCES CONFIGURE_DEPENDS "src/*.cpp")

add_executable(FoxProject ${FOXPROJECT_SOURCES})

target_link_libraries(FoxProject PRIVATE FoxEngine)
target_include_directories(FoxProject SYSTEM PRIVATE ${CMAKE_SOURCE_DIR}/ThirdParty/flip)

# `FoxProject publish` ships the generic player built for the same configuration.
add_dependencies(FoxProject Player)

target_compile_definitions(FoxProject PRIVATE
    FOX_PLAYER_EXE="$<TARGET_FILE:Player>"
)

fox_compile_options(FoxProject)

set_target_properties(FoxProject PROPERTIES
    VS_DEBUGGER_WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
fox_deploy_vcpkg_deps(FoxProject)
