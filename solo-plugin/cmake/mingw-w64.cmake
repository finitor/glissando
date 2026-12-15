# Cross-compiles the plugin for 64-bit Windows with MinGW-w64 (posix threads):
#   cmake -S solo-plugin -B build-solo-plugin-win -DCMAKE_TOOLCHAIN_FILE=$PWD/solo-plugin/cmake/mingw-w64.cmake
# Set MINGW_PREFIX if your compilers are named otherwise (Ubuntu's posix ones:
# MINGW_PREFIX=x86_64-w64-mingw32 and MINGW_SUFFIX=-posix).
set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR x86_64)
if(DEFINED ENV{MINGW_PREFIX})
    set(_prefix $ENV{MINGW_PREFIX})
else()
    set(_prefix x86_64-w64-mingw32)
endif()
set(_suffix "$ENV{MINGW_SUFFIX}")
set(CMAKE_C_COMPILER ${_prefix}-gcc${_suffix})
set(CMAKE_CXX_COMPILER ${_prefix}-g++${_suffix})
set(CMAKE_RC_COMPILER ${_prefix}-windres)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
