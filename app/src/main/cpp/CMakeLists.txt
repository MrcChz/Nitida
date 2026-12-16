cmake_minimum_required(VERSION 3.22.1)
project(nitida CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(nitida SHARED
    jni_bridge.cpp
    nitida/align.cpp
    nitida/align_merge.cpp
    nitida/finish.cpp
    nitida/superres.cpp)

target_include_directories(nitida PRIVATE nitida)
# -O3 + fast math lets clang vectorise the FFT / filters with NEON.
target_compile_options(nitida PRIVATE -O3 -ffast-math -Wall -Wextra)
target_link_libraries(nitida android jnigraphics log)
