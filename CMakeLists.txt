cmake_minimum_required(VERSION 3.21)
# MagicQ is universal (arm64 + x86_64); must be set before project().
set(CMAKE_OSX_ARCHITECTURES "arm64;x86_64" CACHE STRING "")
set(CMAKE_OSX_DEPLOYMENT_TARGET "13.0" CACHE STRING "")
project(magicplug VERSION 0.1.0 LANGUAGES CXX)

# MagicQ 1.9.9.1 ships Qt 6.11.1 — build against the exact same SDK.
set(MAGICQ_QT_SDK "$ENV{HOME}/Qt/6.11.1/macos" CACHE PATH "Qt SDK matching MagicQ's Qt")
list(PREPEND CMAKE_PREFIX_PATH "${MAGICQ_QT_SDK}")

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

find_package(Qt6 6.11.1 EXACT REQUIRED COMPONENTS Core Gui Widgets Network)

add_library(magicplug SHARED
    src/bootstrap.cpp
    src/objectdump.cpp
    src/objectdump.h
    src/core.h
    src/poc.cpp
    src/native.h
    src/native.cpp
    src/server.cpp
    src/plugins.cpp src/netwatch.cpp src/crash.cpp
)
target_link_libraries(magicplug PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network "-framework CoreGraphics")
target_compile_definitions(magicplug PRIVATE QT_NO_KEYWORDS MAGICPLUG_VERSION="${PROJECT_VERSION}")
set_target_properties(magicplug PROPERTIES
    PREFIX "lib"
    SKIP_BUILD_RPATH ON          # never resolve Qt from the SDK at runtime
    CXX_VISIBILITY_PRESET hidden
)

# Point Qt references at MagicQ's bundled dylibs (@executable_path/../Frameworks/libQt6*.6.11.1.dylib)
add_custom_command(TARGET magicplug POST_BUILD
    COMMAND "${CMAKE_SOURCE_DIR}/tools/retarget-qt.sh" "$<TARGET_FILE:magicplug>"
    COMMENT "Retargeting Qt references to MagicQ's bundled Qt")
