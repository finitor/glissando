# Glissando as a protocol plugin for the Solo HF modem runtime
# (https://github.com/finitor/solo): libglissando_protocol, loaded by
# solo-host, solo-web and solo-app from their plugin folder. See README.md.
#
#   cmake -S solo-plugin -B build-solo-plugin -DCMAKE_BUILD_TYPE=Release
#   cmake --build build-solo-plugin -j
#   ctest --test-dir build-solo-plugin --output-on-failure
#
# It is built from modem/ (MIT) and the app's chat layer,
# app/src/text_messaging/ (LGPL-2.1, with BSD-licensed parts), so the plugin
# as a whole is LGPL-2.1. It includes only Solo's two plugin ABI headers,
# copied into solo_abi/, and links nothing else of Solo's.
cmake_minimum_required(VERSION 3.24)
project(glissando_solo_plugin VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()
# Everything in one module, and only the entry point exported.
set(CMAKE_C_VISIBILITY_PRESET hidden)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)
set(CMAKE_VISIBILITY_INLINES_HIDDEN ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(WARNINGS_AS_ERRORS_FLAGS -Wall -Wextra -Werror)
# GCC 12 warns of an overlapping memcpy in "text" + std::string, where there is
# none (GCC bug 105651, fixed in 13 and worked around in later 12 releases).
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL 12
   AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 13)
    list(APPEND WARNINGS_AS_ERRORS_FLAGS -Wno-restrict)
endif()

find_package(Threads REQUIRED)
enable_testing()

# SQLite, built in from its amalgamation, so the plugin is one file with
# nothing to install beside it on any platform. The chat layer keeps its
# messages in a database in memory.
include(FetchContent)
FetchContent_Declare(sqlite_amalgamation
    URL https://www.sqlite.org/2026/sqlite-amalgamation-3550000.zip
    URL_HASH SHA3_256=d1ae05ff834bde94ce8d795034d3727ea12fae09711b96703539ba580b824214
    DOWNLOAD_EXTRACT_TIMESTAMP ON)
FetchContent_MakeAvailable(sqlite_amalgamation)
add_library(glissando_sqlite STATIC ${sqlite_amalgamation_SOURCE_DIR}/sqlite3.c)
target_include_directories(glissando_sqlite PUBLIC ${sqlite_amalgamation_SOURCE_DIR})
target_compile_definitions(glissando_sqlite PRIVATE
    SQLITE_THREADSAFE=1 SQLITE_OMIT_LOAD_EXTENSION SQLITE_DEFAULT_MEMSTATUS=0 SQLITE_DQS=0)
target_link_libraries(glissando_sqlite PUBLIC Threads::Threads)

set(GLISSANDO_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/..)
add_subdirectory(${GLISSANDO_ROOT}/modem ${CMAKE_CURRENT_BINARY_DIR}/modem)

# The chat layer, without the parts only the console uses.
set(TM ${GLISSANDO_ROOT}/app/src/text_messaging)
add_library(glissando_chat STATIC
    ${TM}/AnswerTempo.cpp
    ${TM}/FrameCodec.cpp
    ${TM}/HamText.cpp
    ${TM}/HeardStationList.cpp
    ${TM}/MessageStore.cpp
    ${TM}/PartialCopies.cpp
    ${TM}/TextMessagingProtocol.cpp
)
target_include_directories(glissando_chat PUBLIC ${TM})
target_link_libraries(glissando_chat PUBLIC glissando_sqlite Threads::Threads)

# The station: modem, link layer and chat protocol behind one class, with no
# Solo types in it, so it can be tested on its own.
add_library(glissando_station STATIC GlissandoStation.cpp)
target_include_directories(glissando_station PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(glissando_station PUBLIC glissando_modem glissando_chat)
target_compile_options(glissando_station PRIVATE ${WARNINGS_AS_ERRORS_FLAGS})

# The icon Solo shows for the plugin: the app's own (embed_icon.cmake).
set(GLISSANDO_ICON_PNG ${CMAKE_CURRENT_SOURCE_DIR}/../app/contrib/glissando128x128.png)
set(GLISSANDO_ICON_H ${CMAKE_CURRENT_BINARY_DIR}/generated/glissando_icon_png.h)
add_custom_command(
    OUTPUT ${GLISSANDO_ICON_H}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_CURRENT_BINARY_DIR}/generated
    COMMAND ${CMAKE_COMMAND} -DPNG=${GLISSANDO_ICON_PNG} -DOUT=${GLISSANDO_ICON_H}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/embed_icon.cmake
    DEPENDS ${GLISSANDO_ICON_PNG} ${CMAKE_CURRENT_SOURCE_DIR}/embed_icon.cmake
    COMMENT "Embedding the Glissando icon")

add_library(glissando_protocol MODULE glissando_protocol.cpp ${GLISSANDO_ICON_H})
target_include_directories(glissando_protocol PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/solo_abi
                           ${CMAKE_CURRENT_BINARY_DIR}/generated)
target_link_libraries(glissando_protocol PRIVATE glissando_station)
target_compile_options(glissando_protocol PRIVATE ${WARNINGS_AS_ERRORS_FLAGS})
if(APPLE)
    target_link_options(glissando_protocol PRIVATE
        "LINKER:-exported_symbols_list,${CMAKE_CURRENT_SOURCE_DIR}/exports.macos")
elseif(WIN32)
    # One DLL that needs nothing beside it: the compiler's runtime goes inside.
    target_link_options(glissando_protocol PRIVATE -static -static-libgcc -static-libstdc++)
elseif(UNIX)
    target_link_options(glissando_protocol PRIVATE
        "LINKER:--version-script=${CMAKE_CURRENT_SOURCE_DIR}/exports.map" "LINKER:--exclude-libs,ALL")
endif()
target_compile_definitions(glissando_protocol PRIVATE GLISSANDO_PLUGIN_VERSION="${PROJECT_VERSION}")

# The test loads the plugin with dlopen, so it runs where Solo's own Unix
# builds do; a Windows build is checked by building it.
if(WIN32)
    return()
endif()

# Two stations joined by simulated air, each loaded the way Solo loads a
# plugin (dlopen, solo_protocol_register, a state buffer, 10 ms ticks).
add_executable(glissando_plugin_loopback test/PluginLoopbackTest.cpp)
target_include_directories(glissando_plugin_loopback PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/solo_abi)
target_link_libraries(glissando_plugin_loopback PRIVATE ${CMAKE_DL_LIBS})
target_compile_options(glissando_plugin_loopback PRIVATE ${WARNINGS_AS_ERRORS_FLAGS})
add_dependencies(glissando_plugin_loopback glissando_protocol)
add_test(NAME glissando_plugin_loopback
         COMMAND glissando_plugin_loopback $<TARGET_FILE:glissando_protocol>)
