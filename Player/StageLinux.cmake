# The player as `FoxProject publish` ships it on Linux: alone with the shared libraries it needs,
# which it finds beside itself. In the build directory it uses vcpkg's, where the Vulkan loader
# finds the validation layer.
file(REMOVE_RECURSE "${OUTPUT}")
file(MAKE_DIRECTORY "${OUTPUT}")
file(COPY "${PLAYER}" DESTINATION "${OUTPUT}")
get_filename_component(name "${PLAYER}" NAME)
file(RPATH_SET FILE "${OUTPUT}/${name}" NEW_RPATH "$ORIGIN")
if(STEAM)
    file(COPY "${STEAM}" DESTINATION "${OUTPUT}")
endif()
# DirectXTex uses the compiler's OpenMP runtime, which other machines rarely have.
file(GET_RUNTIME_DEPENDENCIES EXECUTABLES "${PLAYER}" RESOLVED_DEPENDENCIES_VAR openmp UNRESOLVED_DEPENDENCIES_VAR missing
    PRE_INCLUDE_REGEXES "^libomp\\.so" PRE_EXCLUDE_REGEXES ".*")
if(missing)
    message(FATAL_ERROR "not found: ${missing}")
endif()
if(openmp)
    file(COPY ${openmp} DESTINATION "${OUTPUT}" FOLLOW_SYMLINK_CHAIN)
endif()
foreach(pattern IN ITEMS "libslang-compiler.so.*" "libslang-glslang-*.so" "libvulkan.so.1")
    file(GLOB libraries "${LIBRARIES}/${pattern}")
    list(FILTER libraries EXCLUDE REGEX "\\.dwarf$")
    if(NOT libraries)
        message(FATAL_ERROR "no ${pattern} in ${LIBRARIES}")
    endif()
    file(COPY ${libraries} DESTINATION "${OUTPUT}" FOLLOW_SYMLINK_CHAIN)
endforeach()
