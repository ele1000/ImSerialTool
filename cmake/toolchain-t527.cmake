set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)

set(T527_SDK_ROOT "/home/forlinx/work/OKT527-linux-sdk1.15.104/OKT527-linux-sdk"
    CACHE PATH "OKT527 Linux SDK root")

set(T527_TOOLCHAIN_BIN
    "${T527_SDK_ROOT}/out/t527/okt527/longan/buildroot/host/bin")
set(T527_SYSROOT
    "${T527_SDK_ROOT}/out/t527/okt527/longan/buildroot/host/aarch64-buildroot-linux-gnu/sysroot")

set(CMAKE_C_COMPILER "${T527_TOOLCHAIN_BIN}/aarch64-none-linux-gnu-gcc")
set(CMAKE_CXX_COMPILER "${T527_TOOLCHAIN_BIN}/aarch64-none-linux-gnu-g++")

set(CMAKE_SYSROOT "${T527_SYSROOT}")
set(CMAKE_FIND_ROOT_PATH "${T527_SYSROOT}")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

set(CMAKE_PREFIX_PATH "${T527_SYSROOT}/usr" CACHE PATH "Target installation prefix")

# Headless target: use the EGL/fbdev + OpenGL ES backend by default.
set(IMGUI_BACKEND "EGL_FBDEV" CACHE STRING "ImGui platform backend: AUTO, SDL2 or EGL_FBDEV")
