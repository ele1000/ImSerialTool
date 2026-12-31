cmake_minimum_required(VERSION 3.16)

project(im_serial VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 11)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Platform backend:
#   AUTO       -> WIN32_DX10 on Windows (including MSYS/Cygwin), EGL/fbdev when cross-compiling, SDL2 otherwise
#   WIN32_DX10 -> Win32 + Direct3D 10 (Windows/MSYS/Cygwin only, needs no SDL2/OpenGL)
#   SDL2       -> SDL2 + OpenGL (desktop, needs a windowing system)
#   EGL_FBDEV  -> raw EGL + OpenGL ES on /dev/fb0 (headless ARM Linux, no Qt/X11/Wayland)
set(IMGUI_BACKEND "AUTO" CACHE STRING "ImGui platform backend: AUTO, WIN32_DX10, SDL2 or EGL_FBDEV")
set_property(CACHE IMGUI_BACKEND PROPERTY STRINGS AUTO WIN32_DX10 SDL2 EGL_FBDEV)

if(IMGUI_BACKEND STREQUAL "AUTO")
    if(WIN32 OR MSYS OR CYGWIN)
        set(IMGUI_BACKEND "WIN32_DX10")
    elseif(CMAKE_CROSSCOMPILING)
        set(IMGUI_BACKEND "EGL_FBDEV")
    else()
        set(IMGUI_BACKEND "SDL2")
    endif()
endif()
message(STATUS "ImGui platform backend: ${IMGUI_BACKEND}")

set(IMGUI_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui")

# ---------------------------------------------------------------------------
# libserialport (cross-platform serial port access, provides the `sp` target)
# ---------------------------------------------------------------------------
add_subdirectory(third_party/sp)

# ---------------------------------------------------------------------------
# Dear ImGui core. The platform + renderer backends are added below, depending
# on the selected backend (imgui_impl_win32 + imgui_impl_dx10, imgui_impl_sdl2 +
# imgui_impl_opengl3, ...).
# ---------------------------------------------------------------------------
add_library(imgui STATIC
    ${IMGUI_DIR}/imgui.cpp
    ${IMGUI_DIR}/imgui_demo.cpp
    ${IMGUI_DIR}/imgui_draw.cpp
    ${IMGUI_DIR}/imgui_tables.cpp
    ${IMGUI_DIR}/imgui_widgets.cpp
)
target_include_directories(imgui PUBLIC
    ${IMGUI_DIR}
    ${IMGUI_DIR}/backends
)
set_target_properties(imgui PROPERTIES CXX_STANDARD 11 CXX_STANDARD_REQUIRED ON)

set(APP_SOURCES
    src/main.cpp
    src/demo.cpp
    src/serial_port.cpp
)

# ---------------------------------------------------------------------------
# Backend selection
# ---------------------------------------------------------------------------
if(IMGUI_BACKEND STREQUAL "WIN32_DX10")

    if(NOT (WIN32 OR MSYS OR CYGWIN))
        message(FATAL_ERROR "IMGUI_BACKEND=WIN32_DX10 只能在 Windows 上使用")
    endif()

    target_sources(imgui PRIVATE
        ${IMGUI_DIR}/backends/imgui_impl_win32.cpp
        ${IMGUI_DIR}/backends/imgui_impl_dx10.cpp
    )

    # dxgi              : 交换链/工厂
    # d3d10             : 设备与交换链（系统自带 d3d10.dll）
    # d3dcompiler       : imgui_impl_dx10 在初始化时编译着色器
    # dwmapi            : imgui_impl_win32 的 DPI / 窗口合成相关调用
    set(IMGUI_DX10_LIBS dxgi dwmapi gdi32)

    if(MSVC)
        list(APPEND IMGUI_DX10_LIBS d3d10 d3dcompiler)
    else()
        # MinGW 的导入库位于 <mingw>/x86_64-w64-mingw32/lib，显式给出提示路径，
        # 因为并非所有 CMake/编译器组合都会自动搜索该目录。
        get_filename_component(_mingw_bin_dir "${CMAKE_CXX_COMPILER}" DIRECTORY)
        set(_mingw_lib_hints
            "${_mingw_bin_dir}/../x86_64-w64-mingw32/lib"
            "/usr/lib/w32api"
        )

        # d3d10 的导入库并非每个发行版都附带（Qt 自带的 mingw730 就没有），
        # 找不到 libd3d10.a 时直接链接系统 d3d10.dll。
        find_library(D3D10_LIBRARY NAMES d3d10 HINTS ${_mingw_lib_hints})
        if(NOT D3D10_LIBRARY)
            find_file(D3D10_DLL NAMES d3d10.dll
                PATHS "$ENV{SystemRoot}/System32" "$ENV{windir}/System32" "C:/Windows/System32"
                NO_DEFAULT_PATH)
            if(NOT D3D10_DLL)
                message(FATAL_ERROR "WIN32_DX10: 找不到 libd3d10.a 或 d3d10.dll")
            endif()
            set(D3D10_LIBRARY "${D3D10_DLL}")
            message(STATUS "WIN32_DX10: 未找到 libd3d10.a，直接链接 ${D3D10_DLL}")
        endif()

        # MinGW 的 d3dcompiler 导入库在部分发行版中叫 d3dcompiler_47
        find_library(D3DCOMPILER_LIBRARY NAMES d3dcompiler d3dcompiler_47 HINTS ${_mingw_lib_hints})
        if(NOT D3DCOMPILER_LIBRARY)
            message(FATAL_ERROR "WIN32_DX10: 找不到 d3dcompiler 导入库")
        endif()

        list(APPEND IMGUI_DX10_LIBS ${D3D10_LIBRARY} ${D3DCOMPILER_LIBRARY})
    endif()
    target_link_libraries(imgui PUBLIC ${IMGUI_DX10_LIBS})

    # 无控制台窗口的 GUI 程序？默认保留控制台，便于看 fprintf 日志。
    list(APPEND APP_SOURCES src/platform_win32_dx10.cpp)

elseif(IMGUI_BACKEND STREQUAL "SDL2")

    find_package(SDL2 CONFIG QUIET)
    if(TARGET SDL2::SDL2)
        set(IMGUI_SDL2_TARGET SDL2::SDL2)
    elseif(TARGET SDL2::SDL2-static)
        set(IMGUI_SDL2_TARGET SDL2::SDL2-static)
    elseif(SDL2_FOUND)
        add_library(imgui_sdl2 INTERFACE)
        target_include_directories(imgui_sdl2 INTERFACE ${SDL2_INCLUDE_DIRS})
        target_link_libraries(imgui_sdl2 INTERFACE ${SDL2_LIBRARIES})
        set(IMGUI_SDL2_TARGET imgui_sdl2)
    else()
        find_package(PkgConfig REQUIRED)
        pkg_check_modules(SDL2_PC REQUIRED sdl2)
        add_library(imgui_sdl2 INTERFACE)
        target_include_directories(imgui_sdl2 INTERFACE ${SDL2_PC_INCLUDE_DIRS})
        target_compile_options(imgui_sdl2 INTERFACE ${SDL2_PC_CFLAGS_OTHER})
        target_link_libraries(imgui_sdl2 INTERFACE ${SDL2_PC_LDFLAGS})
        set(IMGUI_SDL2_TARGET imgui_sdl2)
    endif()

    find_package(OpenGL REQUIRED)

    target_sources(imgui PRIVATE
        ${IMGUI_DIR}/backends/imgui_impl_sdl2.cpp
        ${IMGUI_DIR}/backends/imgui_impl_opengl3.cpp
    )
    target_link_libraries(imgui PUBLIC
        ${IMGUI_SDL2_TARGET}
        OpenGL::GL
    )

    list(APPEND APP_SOURCES src/platform_sdl2.cpp)

elseif(IMGUI_BACKEND STREQUAL "EGL_FBDEV")

    find_library(EGL_LIBRARY NAMES EGL REQUIRED)
    find_library(GLES2_LIBRARY NAMES GLESv2 REQUIRED)
    find_library(MALI_LIBRARY NAMES mali)
    find_path(EGL_INCLUDE_DIR NAMES EGL/egl.h REQUIRED)
    find_path(GLES2_INCLUDE_DIR NAMES GLES2/gl2.h REQUIRED)

    target_sources(imgui PRIVATE
        ${IMGUI_DIR}/backends/imgui_impl_opengl3.cpp
    )
    target_include_directories(imgui PUBLIC
        ${EGL_INCLUDE_DIR}
        ${GLES2_INCLUDE_DIR}
    )
    target_compile_definitions(imgui PUBLIC IMGUI_IMPL_OPENGL_ES2)
    target_link_libraries(imgui PUBLIC
        ${EGL_LIBRARY}
        ${GLES2_LIBRARY}
    )
    if(MALI_LIBRARY)
        target_link_libraries(imgui PUBLIC ${MALI_LIBRARY})
    endif()

    # The Mali EGL headers fall back to <X11/Xlib.h> for plain __unix__. USE_OZONE
    # selects the window-system-independent intptr_t native types instead, which
    # is exactly what the Mali fbdev winsys expects (a pointer-sized handle).
    set(IMGUI_APP_DEFINITIONS USE_OZONE)

    list(APPEND APP_SOURCES src/platform_egl_fbdev.cpp)

else()
    message(FATAL_ERROR "Unknown IMGUI_BACKEND='${IMGUI_BACKEND}' (expected AUTO, WIN32_DX10, SDL2 or EGL_FBDEV)")
endif()

# ---------------------------------------------------------------------------
# Application
# ---------------------------------------------------------------------------
add_executable(${PROJECT_NAME} ${APP_SOURCES})
target_include_directories(${PROJECT_NAME} PRIVATE src ${CMAKE_CURRENT_SOURCE_DIR}/third_party)
target_link_libraries(${PROJECT_NAME} PRIVATE imgui sp ${CMAKE_DL_LIBS})
if(MSYS OR CYGWIN)
    # ghc::filesystem 使用 POSIX 接口（symlink/readlink/utimensat 等），
    # 严格 C++11 模式下 Cygwin/MSYS 头文件默认隐藏这些声明。
    target_compile_definitions(${PROJECT_NAME} PRIVATE _GNU_SOURCE)
endif()
if(IMGUI_APP_DEFINITIONS)
    target_compile_definitions(${PROJECT_NAME} PRIVATE ${IMGUI_APP_DEFINITIONS})
endif()

if(MINGW)
    # 静态链接 MinGW 运行时（libstdc++ / libgcc / winpthread），
    # 这样 <build>/im_serial.exe 可以直接拷到别的 Windows 机器运行，
    # 不需要同时复制 MinGW 的 DLL。
    target_link_options(${PROJECT_NAME} PRIVATE -static)
endif()

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(imgui PRIVATE -Wall -Wextra)
    target_compile_options(${PROJECT_NAME} PRIVATE -Wall -Wextra)
elseif(MSVC)
    # 源文件是 UTF-8（含中文字符串字面量），必须显式告诉 MSVC，
    # 否则中文界面文字会变成乱码。
    target_compile_options(imgui PRIVATE /W4 /utf-8)
    target_compile_options(${PROJECT_NAME} PRIVATE /W4 /utf-8)
endif()

install(TARGETS ${PROJECT_NAME} RUNTIME DESTINATION bin)
