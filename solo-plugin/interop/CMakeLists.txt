# app_station: the Glissando app's chat stack, headless, on Solo's pipe audio,
# for checking that the plugin and the app hear and answer each other. See
# README.md here. Built on its own, not with the plugin:
#
#   cmake -S solo-plugin/interop -B build-interop -DCMAKE_BUILD_TYPE=Release
#   cmake --build build-interop -j
#
# It compiles the app's sources unchanged: modem/, app/src/text_messaging/,
# and the chat modem, transport and transmit queue of app/src/pipeline/,
# with the codec2 the app ships (its DATAC13/DATAC4 modems are opened with
# the rest, though Glissando does not use them). POSIX only: it opens named
# pipes.
cmake_minimum_required(VERSION 3.24)
project(glissando_app_station LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()
find_package(Threads REQUIRED)

set(GLISSANDO_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../..)
set(APP ${GLISSANDO_ROOT}/app)

# SQLite, as the plugin gets it.
include(FetchContent)
FetchContent_Declare(sqlite_amalgamation
    URL https://www.sqlite.org/2026/sqlite-amalgamation-3550000.zip
    URL_HASH SHA3_256=d1ae05ff834bde94ce8d795034d3727ea12fae09711b96703539ba580b824214
    DOWNLOAD_EXTRACT_TIMESTAMP ON)
FetchContent_MakeAvailable(sqlite_amalgamation)
add_library(sqlite3 STATIC ${sqlite_amalgamation_SOURCE_DIR}/sqlite3.c)
target_include_directories(sqlite3 PUBLIC ${sqlite_amalgamation_SOURCE_DIR})
target_compile_definitions(sqlite3 PRIVATE SQLITE_THREADSAFE=1 SQLITE_OMIT_LOAD_EXTENSION)
target_link_libraries(sqlite3 PUBLIC Threads::Threads ${CMAKE_DL_LIBS})

# codec2, from the copy in app/, as app/cmake/BuildCodec2.cmake builds it.
include(ExternalProject)
ExternalProject_Add(build_codec2
    SOURCE_DIR ${APP}/codec2-1.2.0
    BINARY_DIR ${CMAKE_CURRENT_BINARY_DIR}/codec2_build
    CMAKE_ARGS -DUNITTEST=FALSE -DCMAKE_BUILD_TYPE=Release
    INSTALL_COMMAND ""
    BUILD_BYPRODUCTS ${CMAKE_CURRENT_BINARY_DIR}/codec2_build/src/libcodec2${CMAKE_STATIC_LIBRARY_SUFFIX})
add_library(codec2 STATIC IMPORTED)
add_dependencies(codec2 build_codec2)
set_target_properties(codec2 PROPERTIES
    IMPORTED_LOCATION ${CMAKE_CURRENT_BINARY_DIR}/codec2_build/src/libcodec2${CMAKE_STATIC_LIBRARY_SUFFIX})

add_subdirectory(${GLISSANDO_ROOT}/modem ${CMAKE_CURRENT_BINARY_DIR}/modem)

set(TM ${APP}/src/text_messaging)
set(PL ${APP}/src/pipeline)
add_executable(app_station
    app_station.cpp
    ${TM}/AnswerTempo.cpp
    ${TM}/FrameAnnotation.cpp
    ${TM}/FrameCodec.cpp
    ${TM}/HamText.cpp
    ${TM}/HeardStationList.cpp
    ${TM}/KeyingPlan.cpp
    ${TM}/MessageStore.cpp
    ${TM}/PartialCopies.cpp
    ${TM}/SnoopFeed.cpp
    ${TM}/TextMessagingProtocol.cpp
    ${TM}/TextMessagingSession.cpp
    ${PL}/TextMessagingModem.cpp
    ${PL}/TextMessagingTransport.cpp
    ${PL}/TextMessagingTxQueue.cpp)
target_include_directories(app_station PRIVATE
    ${APP}/src ${TM} ${PL} ${APP}/backend/src ${APP}/backend/src/util
    ${APP}/codec2-1.2.0/src ${CMAKE_CURRENT_BINARY_DIR}/codec2_build)
target_link_libraries(app_station PRIVATE glissando_modem sqlite3 codec2 Threads::Threads m)
add_dependencies(app_station build_codec2)
