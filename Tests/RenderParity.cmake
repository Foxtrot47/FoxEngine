# Captures Tests/Captures/parity.json with FoxPlayer and compares it with the reference
# images in the project's Cache/Goldens/<backend>. Skipped (see SKIP_REGULAR_EXPRESSION)
# without references; record them with:
#   FoxPlayer --capture Tests/Captures/parity.json --capture-out <project>/Cache/Goldens/d3d11
if(NOT EXISTS "${GOLDENS}/capture.json")
    message("RenderParity: no reference images in ${GOLDENS}")
    return()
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
