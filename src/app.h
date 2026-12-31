#pragma once

namespace imgui_demo {

// Implemented by the selected platform backend: platform_win32_dx10.cpp
// (Win32 + Direct3D 10), platform_sdl2.cpp (SDL2 + OpenGL) or
// platform_egl_fbdev.cpp (EGL + GLES + /dev/fb0).
int RunApplication();

} // namespace imgui_demo
