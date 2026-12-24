add_executable(FoxCook src/main.cpp src/TextureCommand.cpp)

target_link_libraries(FoxCook PRIVATE FoxEngine)

fox_compile_options(FoxCook)

set_target_properties(FoxCook PROPERTIES
    VS_DEBUGGER_WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
fox_deploy_dlls(FoxCook)
