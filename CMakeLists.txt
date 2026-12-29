cmake_minimum_required(VERSION 3.14)
project(alphawire)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_C_STANDARD 17)

# When building in debug add our extra debug flags
set(CMAKE_C_FLAGS_DEBUG "${CMAKE_C_FLAGS_DEBUG} -DDEBUG -DM_MEM_DEBUG -DM_ASSERT -DM_STACKTRACE")
set(CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG} -DDEBUG -DM_MEM_DEBUG -DM_ASSERT -DM_STACKTRACE")

##########################################
# Alphawire shared library
##########################################

add_library(alphawire SHARED
    src/mlib/mlib-file-stdlib.c
    src/mlib/mlib-log-stdlib.c
    src/mlib/mlib.c
    src/mlib/utf8.c
    src/mlib/utf8.h
    src/aw/aw-backend.c
    src/aw/aw-backend.h
    src/aw/aw-const.h
    src/aw/aw-control.c
    src/aw/aw-control.h
    src/aw/aw-device-list.c
    src/aw/aw-device-list.h
    src/aw/aw-log.c
    src/aw/aw-log.h
    src/aw/aw-util.c
    src/aw/aw-util.h
    src/aw/platform/usb-const.c
    src/aw/platform/usb-const.h
)

set(PTP_IP_FILES
    src/mlib/msock.c
    src/mlib/msock.h
    src/mlib/mxml.c
    src/mlib/mxml.h
    src/aw/platform/ip/ip-stream.c
    src/aw/platform/ip/http-client.c
    src/aw/platform/ip/http-client.h
    src/aw/platform/ip/aw-backend-ip.c
    src/aw/platform/ip/aw-backend-ip.h
)

target_compile_definitions(alphawire PRIVATE M_THREADING M_USE_STDLIB AW_LOG_LEVEL=3 ALPHAWIRE_BUILDING_SHARED_LIB)
target_include_directories(alphawire PUBLIC src)
target_compile_features(alphawire PUBLIC cxx_std_17)

if(APPLE)
    target_sources(alphawire PRIVATE
        src/aw/platform/osx/aw-backend-iokit.c
        src/aw/platform/osx/aw-backend-iokit.h
        ${PTP_IP_FILES}
    )

    target_compile_definitions(alphawire PRIVATE AW_ENABLE_IOKIT AW_ENABLE_IP M_PTHREADS)
    target_compile_options(alphawire PRIVATE -fvisibility=hidden)

    find_library(COCOA_LIBRARY Cocoa REQUIRED)
    find_library(IOKIT_LIBRARY IOKit REQUIRED)
    list(APPEND ALPHAWIRE_LIBS ${COCOA_LIBRARY} ${IOKIT_LIBRARY})
endif()

# MinGW and Visual Studio compiles on Windows
if(WIN32)
    # Add Windows-only sources
    target_sources(alphawire PRIVATE
        src/aw/platform/windows/aw-backend-libusbk.c
        src/aw/platform/windows/aw-backend-libusbk.h
        src/aw/platform/windows/aw-backend-wia.c
        src/aw/platform/windows/aw-backend-wia.h
        src/aw/platform/windows/win-utils.c
        src/aw/platform/windows/win-utils.h
        ${PTP_IP_FILES}
    )

    # Configure backends
    target_compile_definitions(alphawire PRIVATE AW_ENABLE_LIBUSBK AW_ENABLE_WIA AW_ENABLE_IP)

    # Set Windows version to compile to (needed to pick up WIA).
    target_compile_definitions(alphawire PRIVATE WINVER=0x0A00 _WIN32_WINNT=0x0600)

    # Configure libUSBK
    target_include_directories(alphawire PRIVATE libs/libusbk)

    # Socket libs
    list(APPEND ALPHAWIRE_LIBS ws2_32 Iphlpapi)

    # Export functions
    target_compile_definitions(alphawire PRIVATE ALPHAWIRE_BUILDING_SHARED_LIB)

    # MinGW specific
    if (MINGW)
        # MinGW 13 headers are missing IWiaItemExtras, use our own copies of the MinGW 12 versions:
        target_include_directories(alphawire PRIVATE libs/mingw)
        list(APPEND ALPHAWIRE_LIBS mingw32 ${CMAKE_CURRENT_SOURCE_DIR}/libs/mingw/libuuid.a)

        target_compile_options(alphawire PRIVATE -ggdb -Wall)
        target_compile_options(alphawire PRIVATE -fvisibility=hidden)
        list(APPEND ALPHAWIRE_LIBS -static-libgcc -static-libstdc++)
    else()
        # Configure WIA
        list(APPEND ALPHAWIRE_LIBS wiaguid.lib)
    endif()

    list(APPEND ALPHAWIRE_LIBS dbghelp.lib)
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_sources(alphawire PRIVATE
        src/aw/platform/libusb/aw-backend-libusb.c
        src/aw/platform/libusb/aw-backend-libusb.h
        ${PTP_IP_FILES}
    )

    find_package(PkgConfig)
    if (PKG_CONFIG_FOUND)
        pkg_check_modules(LIBUSB libusb-1.0)
    endif()

    set(CMAKE_C_FLAGS_DEBUG "${CMAKE_C_FLAGS_DEBUG} -DM_LIBBACKTRACE")
    set(CMAKE_CXX_FLAGS_DEBUG "${CMAKE_C_FLAGS_DEBUG} -DM_LIBBACKTRACE")

    if (CMAKE_BUILD_TYPE STREQUAL "Debug")
        target_link_libraries(alphawire PRIVATE backtrace)
    endif()

    if (LIBUSB_FOUND)
        target_link_libraries(alphawire PRIVATE ${LIBUSB_LIBRARIES})
        target_include_directories(alphawire PRIVATE ${LIBUSB_INCLUDE_DIRS})
    else()
        # Fallback if pkg-config fails
        find_path(LIBUSB_INCLUDE_DIR libusb.h PATH_SUFFIXES libusb-1.0)
        find_library(LIBUSB_LIBRARY usb-1.0)
        if (LIBUSB_INCLUDE_DIR AND LIBUSB_LIBRARY)
            target_include_directories(alphawire PRIVATE ${LIBUSB_INCLUDE_DIR})
            target_link_libraries(alphawire PRIVATE ${LIBUSB_LIBRARY})
        endif()
    endif()

    target_compile_definitions(alphawire PRIVATE AW_ENABLE_LIBUSB AW_ENABLE_IP)
    target_compile_definitions(alphawire PRIVATE M_PTHREADS)
endif()

include(FetchContent)
option(AW_ENABLE_SSH "Build SSH forwarding with static libssh2 and mbedTLS" OFF)
if(AW_ENABLE_SSH)
    include(cmake/ssh.cmake)
    aw_enable_ssh()
    if(WIN32)
        target_link_libraries(alphawire PRIVATE bcrypt)
    endif()
endif()

target_link_libraries(alphawire PUBLIC ${ALPHAWIRE_LIBS})

##########################################
# Alphawire UI
##########################################

add_library(alphawire_ui_common STATIC
    src/imgui/imgui.cpp
    src/imgui/imgui_demo.cpp
    src/imgui/imgui_draw.cpp
    src/imgui/imgui_impl_opengl3.cpp
    src/imgui/imgui_impl_sdl3.cpp
    src/imgui/imgui_tables.cpp
    src/imgui/imgui_widgets.cpp
    src/mlib/marena.c
    src/mlib/marena.h
    src/mlib/mlib-file-stdlib.c
    src/mlib/mlib-log-stdlib.c
    src/mlib/mlib.c
    src/mlib/mlib.h
    src/mlib/utf8.c
    src/mlib/utf8.h
    src/ui/ui-context.h
    src/ui/ui-credentials.cpp
    src/ui/ui-live-view.cpp
    src/ui/ui-live-view.h
    src/ui/ui-main.cpp
    src/ui/ui-main.h
)

target_compile_definitions(alphawire_ui_common PUBLIC M_THREADING M_USE_STDLIB AW_LOG_LEVEL=3)
target_include_directories(alphawire_ui_common PUBLIC src src/imgui)
target_compile_features(alphawire_ui_common PUBLIC cxx_std_17)

# Function for fetching external git project
function(include_dependency libName gitURL gitTag)
    # setup the declare
    FetchContent_Declare(${libName}
        GIT_REPOSITORY ${gitURL}
        GIT_TAG        ${gitTag}
        GIT_SHALLOW    TRUE
        GIT_PROGRESS   TRUE
    )
    FetchContent_MakeAvailable(${libName})
endfunction()

# SDL3 - Use local if available otherwise download and compile
find_package(SDL3 QUIET)
if (NOT SDL3_FOUND)
    message(STATUS "Getting SDL3 from Github")
    include_dependency(SDL3 https://github.com/libsdl-org/SDL.git release-3.2.16)
else()
    message(STATUS "Using local SDL3")
endif()

# Configure SDL
target_include_directories(alphawire_ui_common PUBLIC ${SDL3_INCLUDE_DIRS})
target_compile_definitions(alphawire_ui_common PUBLIC SDL_MAIN_USE_CALLBACKS)
list(APPEND ALPHAWIREUI_LIBS SDL3::SDL3)

# Link alphawire lib to ui
list(APPEND ALPHAWIREUI_LIBS alphawire)
target_compile_definitions(alphawire_ui_common PUBLIC ALPHAWIRE_IMPORTING_SHARED_LIB)

if(APPLE)
    target_compile_definitions(alphawire_ui_common PUBLIC M_PTHREADS)
    find_package(OpenGL REQUIRED)
    find_library(COCOA_LIBRARY Cocoa REQUIRED)
    find_library(IOKIT_LIBRARY IOKit REQUIRED)
    list(APPEND ALPHAWIREUI_LIBS ${COCOA_LIBRARY} ${OPENGL_LIBRARIES} ${IOKIT_LIBRARY})
endif()

# MinGW and Visual Studio compiles on Windows
if(WIN32)
    # Set Windows version to compile to (this just matches alphawire library - but probably doesnt need to)
    target_compile_definitions(alphawire_ui_common PUBLIC WINVER=0x0A00 _WIN32_WINNT=0x0600)
    target_compile_definitions(alphawire_ui_common PUBLIC AW_ENABLE_LIBUSBK AW_ENABLE_WIA AW_ENABLE_IP)

    # MinGW specific
    if (MINGW)
        target_compile_options(alphawire_ui_common PUBLIC -ggdb -Wall -mconsole)
        list(APPEND ALPHAWIREUI_LIBS mingw32 -static-libgcc -static-libstdc++)
    else()
        target_link_options(alphawire_ui_common PUBLIC /SUBSYSTEM:CONSOLE)
    endif()

    # ImGUI
    list(APPEND ALPHAWIREUI_LIBS opengl32)
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_compile_definitions(alphawire_ui_common PUBLIC M_PTHREADS)
    find_package(OpenGL REQUIRED)
    list(APPEND ALPHAWIREUI_LIBS OpenGL::GL)
endif()

target_link_libraries(alphawire_ui_common PUBLIC ${ALPHAWIREUI_LIBS})

add_executable(alphawireui src/ui/ui-ptp-debug.cpp src/ui/ui-ptp-debug.h)
add_executable(awiremulti src/ui/ui-multicam.cpp)
find_package(Threads REQUIRED)
foreach(ui_target alphawireui awiremulti)
    target_link_libraries(${ui_target} PRIVATE alphawire_ui_common Threads::Threads)
    if(WIN32)
        # Copy SDL binary to runtime directory
        add_custom_command(
            TARGET ${ui_target} POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:SDL3::SDL3>" "$<TARGET_FILE_DIR:${ui_target}>"
            VERBATIM
        )
    endif()
endforeach()
