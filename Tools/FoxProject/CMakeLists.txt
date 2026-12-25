file(GLOB FOXPROJECT_SOURCES CONFIGURE_DEPENDS "src/*.cpp")

add_executable(FoxProject ${FOXPROJECT_SOURCES})

target_link_libraries(FoxProject PRIVATE FoxEngine)
target_include_directories(FoxProject SYSTEM PRIVATE ${CMAKE_SOURCE_DIR}/ThirdParty/flip)

# `FoxProject publish` ships the generic player built for the same configuration.
add_dependencies(FoxProject Player)

if(WIN32)
    set(_player "$<TARGET_FILE:Player>")
else()
    set(_player "$<TARGET_FILE_DIR:Player>/publish/$<TARGET_FILE_NAME:Player>") # see Player/StageLinux.cmake
endif()
target_compile_definitions(FoxProject PRIVATE
    FOX_PLAYER_EXE="${_player}"
    FOX_LIBRARY_LICENSES="${_VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/share"
)

if(FOX_NRD)
    target_compile_definitions(FoxProject PRIVATE FOX_NRD_LICENSE="${FOX_NRD_LICENSE}")
endif()

fox_compile_options(FoxProject)

set_target_properties(FoxProject PROPERTIES
    VS_DEBUGGER_WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
fox_deploy_dlls(FoxProject)
