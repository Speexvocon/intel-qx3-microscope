add_executable(cpia_tests cpia_tests.cpp)
target_link_libraries(cpia_tests PRIVATE cpia_core)
add_test(NAME cpia_protocol COMMAND cpia_tests)

add_test(NAME cpia_recording_replay COMMAND qx3-cli replay
    "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/tiny-synthetic.qx3iso")
set_tests_properties(cpia_recording_replay PROPERTIES
    PASS_REGULAR_EXPRESSION "Received frames: 1. decoded: 1. malformed: 0. discontinuities: 1. overflows: 0")

if(QX3_BUILD_WINDOWS)
    add_executable(qx3_session_removal_tests session_removal_tests.cpp
        "${PROJECT_SOURCE_DIR}/src/session/session.cpp")
    target_link_libraries(qx3_session_removal_tests PRIVATE cpia_core)
    add_test(NAME qx3_session_removal COMMAND qx3_session_removal_tests)
    set_tests_properties(qx3_session_removal PROPERTIES TIMEOUT 10)
endif()
