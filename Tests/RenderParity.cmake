# Captures SPEC with FoxPlayer on the backend RHI and compares it with the reference images in
# GOLDENS. Skipped (see SKIP_REGULAR_EXPRESSION) without references; record them with:
#   FoxPlayer --capture <spec> --capture-out <goldens>        (FOX_RHI selects the backend)
# DRIVER limits the Vulkan loader to one driver, e.g. "*lvp*" for Mesa's CPU driver.
if(NOT EXISTS "${GOLDENS}/capture.json")
    message("RenderParity: no reference images in ${GOLDENS}")
    return()
endif()
set(ENV{FOX_RHI} "${RHI}")
if(DRIVER)
    set(ENV{VK_LOADER_DRIVERS_SELECT} "${DRIVER}")
endif()
execute_process(COMMAND "${PLAYER}" --project "${PROJECT}" --capture "${SPEC}" --capture-out "${OUTPUT}"
    RESULT_VARIABLE result)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "capture failed (${result}); see ${PROJECT}/FoxEngine.log")
endif()
execute_process(COMMAND "${FOXPROJECT}" --project "${PROJECT}" compare "${GOLDENS}" "${OUTPUT}"
    RESULT_VARIABLE result)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "images differ from ${GOLDENS}; error maps: ${OUTPUT}/*.flip.png")
endif()
