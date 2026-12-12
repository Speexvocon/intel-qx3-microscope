cmake_minimum_required(VERSION 3.20)
project(qx3-revival VERSION 0.1.0 LANGUAGES CXX)

option(QX3_BUILD_WINDOWS "Build the WinUSB transport and Win32 viewer" ${WIN32})

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(cpia_core src/cpia/cpia.cpp)
target_include_directories(cpia_core PUBLIC src)

add_executable(qx3-cli apps/cli/main.cpp apps/cli/diagnostics.cpp)
target_link_libraries(qx3-cli PRIVATE cpia_core)

if(QX3_BUILD_WINDOWS)
    if(NOT WIN32)
        message(FATAL_ERROR "The WinUSB transport requires a Windows SDK.")
    endif()

    add_compile_definitions(_WIN32_WINNT=0x0603 WINVER=0x0603 WIN32_LEAN_AND_MEAN NOMINMAX)

    add_library(qx3_winusb src/windows/winusb.cpp)
    target_include_directories(qx3_winusb PUBLIC src)
    target_link_libraries(qx3_winusb PRIVATE winusb setupapi cfgmgr32 ole32 advapi32)

    add_library(qx3_session src/session/session.cpp src/session/save_bmp.cpp)
    target_link_libraries(qx3_session PUBLIC cpia_core qx3_winusb)

    target_compile_definitions(qx3-cli PRIVATE QX3_HAVE_WINUSB)
    target_link_libraries(qx3-cli PRIVATE qx3_session)

    add_executable(qx3-viewer WIN32 apps/viewer/main.cpp)
    target_link_libraries(qx3-viewer PRIVATE qx3_session user32 gdi32 comdlg32 shell32)
    if(MINGW)
        target_link_options(qx3-viewer PRIVATE -municode)
        target_link_options(qx3-cli PRIVATE -municode)
    endif()
endif()

include(CTest)
if(BUILD_TESTING)
    add_subdirectory(tests)
endif()
