// Raw EGL + OpenGL ES backend for headless ARM Linux.
//
// This backend talks directly to the Mali/T527 framebuffer (no Qt, X11 or
// Wayland). It mirrors what Qt's "eglfs_mali" integration does:
//   * configure /dev/fb0 for 32bpp
//   * eglGetDisplay(EGL_DEFAULT_DISPLAY)
//   * a tiny fbdev window (two unsigned shorts: width, height)
//   * EGL window surface + OpenGL ES 2 context
//
// Keyboard / mouse / touchscreen input is read straight from /dev/input/event*.

#include "app.h"
#include "demo.h"

#include "imgui.h"
#include "backends/imgui_impl_opengl3.h"

#include <EGL/egl.h>
#include <GLES2/gl2.h>

#include <dirent.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <poll.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

// Same layout as Qt's eglfs_mali integration (and Mali's fbdev_window).
struct FbdevWindow {
    unsigned short width;
    unsigned short height;
};

struct EglState {
    EGLDisplay display;
    EGLSurface surface;
    EGLContext context;
    EGLConfig config;
    FbdevWindow window;

    EglState()
        : display(EGL_NO_DISPLAY)
        , surface(EGL_NO_SURFACE)
        , context(EGL_NO_CONTEXT)
        , config(nullptr)
    {
        window.width = 0;
        window.height = 0;
    }
};

struct InputDevice {
    int fd;
    bool pointer;
    bool touch;
    bool keyboard;
    int absMinX;
    int absMaxX;
    int absMinY;
    int absMaxY;
};

struct InputState {
    std::vector<InputDevice> devices;
    std::vector<pollfd> pollfds;
    float mouseX;
    float mouseY;
    float wheelDelta;
    bool shift;
    bool posDirty;
    bool buttonDown[5];
    bool buttonSubmitted[5];
    int screenWidth;
    int screenHeight;

    InputState()
        : mouseX(0.0f)
        , mouseY(0.0f)
        , wheelDelta(0.0f)
        , shift(false)
        , posDirty(false)
        , screenWidth(0)
        , screenHeight(0)
    {
        for (int i = 0; i < 5; ++i) {
            buttonDown[i] = false;
            buttonSubmitted[i] = false;
        }
    }
};

volatile sig_atomic_t g_quit = 0;

void onQuitSignal(int)
{
    g_quit = 1;
}

double nowSeconds()
{
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<double>(ts.tv_sec) + static_cast<double>(ts.tv_nsec) * 1e-9;
}

bool bitSet(const unsigned char *bits, int bit)
{
    return (bits[bit / 8] & (1u << (bit % 8))) != 0;
}

// ---------------------------------------------------------------------------
// Framebuffer
// ---------------------------------------------------------------------------

void configureFramebuffer()
{
    const int fd = open("/dev/fb0", O_RDWR);
    if (fd < 0) {
        std::fprintf(stderr, "[fbdev] cannot open /dev/fb0: %s\n", std::strerror(errno));
        return;
    }

    fb_var_screeninfo vinfo;
    std::memset(&vinfo, 0, sizeof(vinfo));
    if (ioctl(fd, FBIOGET_VSCREENINFO, &vinfo) < 0) {
        std::fprintf(stderr, "[fbdev] FBIOGET_VSCREENINFO failed: %s\n", std::strerror(errno));
        close(fd);
        return;
    }

    vinfo.bits_per_pixel = 32;
    vinfo.red.length = 8;
    vinfo.green.length = 8;
    vinfo.blue.length = 8;
    vinfo.transp.length = 8;
    vinfo.blue.offset = 0;
    vinfo.green.offset = 8;
    vinfo.red.offset = 16;
    vinfo.transp.offset = 24;

    if (ioctl(fd, FBIOPUT_VSCREENINFO, &vinfo) < 0)
        std::fprintf(stderr, "[fbdev] FBIOPUT_VSCREENINFO failed: %s\n", std::strerror(errno));

    close(fd);
}

void queryScreenSize(int &width, int &height)
{
    width = 0;
    height = 0;

    if (const char *env = std::getenv("IMGUI_FB_WIDTH"))
        width = std::atoi(env);
    if (const char *env = std::getenv("IMGUI_FB_HEIGHT"))
        height = std::atoi(env);

    if (width <= 0 || height <= 0) {
        const int fd = open("/dev/fb0", O_RDONLY);
        if (fd >= 0) {
            fb_var_screeninfo vinfo;
            std::memset(&vinfo, 0, sizeof(vinfo));
            if (ioctl(fd, FBIOGET_VSCREENINFO, &vinfo) == 0) {
                if (width <= 0)
                    width = static_cast<int>(vinfo.xres);
                if (height <= 0)
                    height = static_cast<int>(vinfo.yres);
            }
            close(fd);
        }
    }

    if (width <= 0)
        width = 1280;
    if (height <= 0)
        height = 720;

    // FbdevWindow stores dimensions as unsigned short.
    if (width > 65535)
        width = 65535;
    if (height > 65535)
        height = 65535;
}

// ---------------------------------------------------------------------------
// EGL
// ---------------------------------------------------------------------------

bool chooseConfig(EGLDisplay display, EGLConfig &config)
{
    const EGLint withAlpha[] = {
        EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
        EGL_RED_SIZE, 8,
        EGL_GREEN_SIZE, 8,
        EGL_BLUE_SIZE, 8,
        EGL_ALPHA_SIZE, 8,
        EGL_DEPTH_SIZE, 0,
        EGL_STENCIL_SIZE, 0,
        EGL_NONE
    };
    const EGLint withoutAlpha[] = {
        EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
        EGL_RED_SIZE, 8,
        EGL_GREEN_SIZE, 8,
        EGL_BLUE_SIZE, 8,
        EGL_NONE
    };
    const EGLint minimal[] = {
        EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
        EGL_NONE
    };

    const EGLint *attempts[] = { withAlpha, withoutAlpha, minimal };
    for (std::size_t i = 0; i < sizeof(attempts) / sizeof(attempts[0]); ++i) {
        EGLint count = 0;
        if (eglChooseConfig(display, attempts[i], &config, 1, &count) && count > 0)
            return true;
    }
    return false;
}

bool initEgl(EglState &state, int width, int height)
{
    state.display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (state.display == EGL_NO_DISPLAY) {
        std::fprintf(stderr, "[egl] eglGetDisplay failed\n");
        return false;
    }

    EGLint major = 0;
    EGLint minor = 0;
    if (!eglInitialize(state.display, &major, &minor)) {
        std::fprintf(stderr, "[egl] eglInitialize failed: 0x%x\n", eglGetError());
        return false;
    }
    std::fprintf(stderr, "[egl] EGL %d.%d\n", major, minor);

    if (!chooseConfig(state.display, state.config)) {
        std::fprintf(stderr, "[egl] eglChooseConfig failed: 0x%x\n", eglGetError());
        return false;
    }

    state.window.width = static_cast<unsigned short>(width);
    state.window.height = static_cast<unsigned short>(height);
    state.surface = eglCreateWindowSurface(
        state.display, state.config,
        reinterpret_cast<EGLNativeWindowType>(&state.window), nullptr);
    if (state.surface == EGL_NO_SURFACE) {
        std::fprintf(stderr, "[egl] eglCreateWindowSurface failed: 0x%x\n", eglGetError());
        return false;
    }

    eglBindAPI(EGL_OPENGL_ES_API);

    const EGLint contextAttribs[] = {
        EGL_CONTEXT_CLIENT_VERSION, 2,
        EGL_NONE
    };
    state.context = eglCreateContext(state.display, state.config, EGL_NO_CONTEXT, contextAttribs);
    if (state.context == EGL_NO_CONTEXT) {
        std::fprintf(stderr, "[egl] eglCreateContext failed: 0x%x\n", eglGetError());
        return false;
    }

    if (!eglMakeCurrent(state.display, state.surface, state.surface, state.context)) {
        std::fprintf(stderr, "[egl] eglMakeCurrent failed: 0x%x\n", eglGetError());
        return false;
    }

    const GLubyte *glVersion = glGetString(GL_VERSION);
    if (glVersion)
        std::fprintf(stderr, "[gles] %s\n", reinterpret_cast<const char *>(glVersion));

    eglSwapInterval(state.display, 1);
    return true;
}

void shutdownEgl(EglState &state)
{
    if (state.display == EGL_NO_DISPLAY)
        return;

    eglMakeCurrent(state.display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if (state.context != EGL_NO_CONTEXT)
        eglDestroyContext(state.display, state.context);
    if (state.surface != EGL_NO_SURFACE)
        eglDestroySurface(state.display, state.surface);
    eglTerminate(state.display);

    state.context = EGL_NO_CONTEXT;
    state.surface = EGL_NO_SURFACE;
    state.display = EGL_NO_DISPLAY;
}

// ---------------------------------------------------------------------------
// Input (evdev)
// ---------------------------------------------------------------------------

ImGuiKey mapKey(int code)
{
    switch (code) {
    case KEY_TAB: return ImGuiKey_Tab;
    case KEY_LEFT: return ImGuiKey_LeftArrow;
    case KEY_RIGHT: return ImGuiKey_RightArrow;
    case KEY_UP: return ImGuiKey_UpArrow;
    case KEY_DOWN: return ImGuiKey_DownArrow;
    case KEY_PAGEUP: return ImGuiKey_PageUp;
    case KEY_PAGEDOWN: return ImGuiKey_PageDown;
    case KEY_HOME: return ImGuiKey_Home;
    case KEY_END: return ImGuiKey_End;
    case KEY_INSERT: return ImGuiKey_Insert;
    case KEY_DELETE: return ImGuiKey_Delete;
    case KEY_BACKSPACE: return ImGuiKey_Backspace;
    case KEY_SPACE: return ImGuiKey_Space;
    case KEY_ENTER: return ImGuiKey_Enter;
    case KEY_KPENTER: return ImGuiKey_KeypadEnter;
    case KEY_ESC: return ImGuiKey_Escape;
    case KEY_LEFTCTRL: return ImGuiKey_LeftCtrl;
    case KEY_RIGHTCTRL: return ImGuiKey_RightCtrl;
    case KEY_LEFTSHIFT: return ImGuiKey_LeftShift;
    case KEY_RIGHTSHIFT: return ImGuiKey_RightShift;
    case KEY_LEFTALT: return ImGuiKey_LeftAlt;
    case KEY_RIGHTALT: return ImGuiKey_RightAlt;
    case KEY_LEFTMETA: return ImGuiKey_LeftSuper;
    case KEY_RIGHTMETA: return ImGuiKey_RightSuper;
    case KEY_CAPSLOCK: return ImGuiKey_CapsLock;
    case KEY_SCROLLLOCK: return ImGuiKey_ScrollLock;
    case KEY_NUMLOCK: return ImGuiKey_NumLock;
    case KEY_SYSRQ: return ImGuiKey_PrintScreen;
    case KEY_PAUSE: return ImGuiKey_Pause;
    case KEY_APOSTROPHE: return ImGuiKey_Apostrophe;
    case KEY_COMMA: return ImGuiKey_Comma;
    case KEY_MINUS: return ImGuiKey_Minus;
    case KEY_DOT: return ImGuiKey_Period;
    case KEY_SLASH: return ImGuiKey_Slash;
    case KEY_SEMICOLON: return ImGuiKey_Semicolon;
    case KEY_EQUAL: return ImGuiKey_Equal;
    case KEY_LEFTBRACE: return ImGuiKey_LeftBracket;
    case KEY_BACKSLASH: return ImGuiKey_Backslash;
    case KEY_RIGHTBRACE: return ImGuiKey_RightBracket;
    case KEY_GRAVE: return ImGuiKey_GraveAccent;
    default: break;
    }

    if (code >= KEY_A && code <= KEY_Z)
        return static_cast<ImGuiKey>(ImGuiKey_A + (code - KEY_A));
    if (code >= KEY_F1 && code <= KEY_F12)
        return static_cast<ImGuiKey>(ImGuiKey_F1 + (code - KEY_F1));
    if (code == KEY_1) return ImGuiKey_1;
    if (code == KEY_2) return ImGuiKey_2;
    if (code == KEY_3) return ImGuiKey_3;
    if (code == KEY_4) return ImGuiKey_4;
    if (code == KEY_5) return ImGuiKey_5;
    if (code == KEY_6) return ImGuiKey_6;
    if (code == KEY_7) return ImGuiKey_7;
    if (code == KEY_8) return ImGuiKey_8;
    if (code == KEY_9) return ImGuiKey_9;
    if (code == KEY_0) return ImGuiKey_0;

    return ImGuiKey_None;
}

int keyToChar(int code, bool shift)
{
    if (code >= KEY_A && code <= KEY_Z) {
        int ch = 'a' + (code - KEY_A);
        return shift ? (ch - 'a' + 'A') : ch;
    }

    switch (code) {
    case KEY_1: return shift ? '!' : '1';
    case KEY_2: return shift ? '@' : '2';
    case KEY_3: return shift ? '#' : '3';
    case KEY_4: return shift ? '$' : '4';
    case KEY_5: return shift ? '%' : '5';
    case KEY_6: return shift ? '^' : '6';
    case KEY_7: return shift ? '&' : '7';
    case KEY_8: return shift ? '*' : '8';
    case KEY_9: return shift ? '(' : '9';
    case KEY_0: return shift ? ')' : '0';
    case KEY_SPACE: return ' ';
    case KEY_MINUS: return shift ? '_' : '-';
    case KEY_EQUAL: return shift ? '+' : '=';
    case KEY_LEFTBRACE: return shift ? '{' : '[';
    case KEY_RIGHTBRACE: return shift ? '}' : ']';
    case KEY_BACKSLASH: return shift ? '|' : '\\';
    case KEY_SEMICOLON: return shift ? ':' : ';';
    case KEY_APOSTROPHE: return shift ? '"' : '\'';
    case KEY_GRAVE: return shift ? '~' : '`';
    case KEY_COMMA: return shift ? '<' : ',';
    case KEY_DOT: return shift ? '>' : '.';
    case KEY_SLASH: return shift ? '?' : '/';
    default: return 0;
    }
}

void handleKeyEvent(InputState &state, int code, bool down)
{
    ImGuiIO &io = ImGui::GetIO();

    if (code == KEY_ESC && down)
        g_quit = 1;
    if (code == KEY_LEFTSHIFT || code == KEY_RIGHTSHIFT)
        state.shift = down;

    // Mouse buttons are only queued here and submitted on SYN_REPORT, after the
    // position update. Some touch controllers report BTN_TOUCH before ABS_X/Y,
    // which would otherwise make ImGui start a drag at the old cursor position.
    switch (code) {
    case BTN_LEFT:
    case BTN_TOUCH:
        state.buttonDown[0] = down;
        return;
    case BTN_RIGHT:
        state.buttonDown[1] = down;
        return;
    case BTN_MIDDLE:
        state.buttonDown[2] = down;
        return;
    case BTN_SIDE:
        state.buttonDown[3] = down;
        return;
    case BTN_EXTRA:
        state.buttonDown[4] = down;
        return;
    default:
        break;
    }

    const ImGuiKey key = mapKey(code);
    if (key != ImGuiKey_None)
        io.AddKeyEvent(key, down);

    if (down) {
        const int ch = keyToChar(code, state.shift);
        if (ch > 0) {
            char text[2] = { static_cast<char>(ch), '\0' };
            io.AddInputCharactersUTF8(text);
        }
    }
}

void clampMouse(InputState &state)
{
    if (state.mouseX < 0.0f)
        state.mouseX = 0.0f;
    if (state.mouseY < 0.0f)
        state.mouseY = 0.0f;
    if (state.mouseX > static_cast<float>(state.screenWidth))
        state.mouseX = static_cast<float>(state.screenWidth);
    if (state.mouseY > static_cast<float>(state.screenHeight))
        state.mouseY = static_cast<float>(state.screenHeight);
}

// Submit one evdev report as an ordered ImGui event batch: position first, then
// buttons. This mirrors how a real windowing system feeds ImGui and avoids
// spurious drags when a touch controller reports the button before the axes.
void flushInputFrame(InputState &state)
{
    ImGuiIO &io = ImGui::GetIO();

    if (state.posDirty) {
        io.AddMousePosEvent(state.mouseX, state.mouseY);
        state.posDirty = false;
    }

    for (int i = 0; i < 5; ++i) {
        if (state.buttonDown[i] != state.buttonSubmitted[i]) {
            io.AddMouseButtonEvent(i, state.buttonDown[i]);
            state.buttonSubmitted[i] = state.buttonDown[i];
        }
    }

    if (state.wheelDelta != 0.0f) {
        io.AddMouseWheelEvent(0.0f, state.wheelDelta);
        state.wheelDelta = 0.0f;
    }
}

void handleEvent(InputState &state, const InputDevice &device, const input_event &event)
{
    static const bool debug = std::getenv("IMGUI_INPUT_DEBUG") != nullptr;
    if (debug && event.type != EV_SYN) {
        std::fprintf(stderr, "[input] type=%u code=%u value=%d\n",
                     event.type, event.code, event.value);
    }

    if (event.type == EV_SYN) {
        if (event.code == SYN_REPORT)
            flushInputFrame(state);
        return;
    }

    if (event.type == EV_KEY) {
        handleKeyEvent(state, event.code, event.value != 0);
    } else if (event.type == EV_REL) {
        if (event.code == REL_X) {
            state.mouseX += static_cast<float>(event.value);
        } else if (event.code == REL_Y) {
            state.mouseY += static_cast<float>(event.value);
        } else if (event.code == REL_WHEEL) {
            state.wheelDelta += static_cast<float>(event.value);
            return;
        } else {
            return;
        }
        clampMouse(state);
        state.posDirty = true;
    } else if (event.type == EV_ABS) {
        if (event.code == ABS_X || event.code == ABS_MT_POSITION_X) {
            if (device.absMaxX > device.absMinX)
                state.mouseX = static_cast<float>(event.value - device.absMinX)
                    * static_cast<float>(state.screenWidth)
                    / static_cast<float>(device.absMaxX - device.absMinX);
            else
                state.mouseX = static_cast<float>(event.value);
        } else if (event.code == ABS_Y || event.code == ABS_MT_POSITION_Y) {
            if (device.absMaxY > device.absMinY)
                state.mouseY = static_cast<float>(event.value - device.absMinY)
                    * static_cast<float>(state.screenHeight)
                    / static_cast<float>(device.absMaxY - device.absMinY);
            else
                state.mouseY = static_cast<float>(event.value);
        } else {
            return;
        }
        clampMouse(state);
        state.posDirty = true;
    }
}

void addInputDevice(InputState &state, const char *path)
{
    const int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        return;

    unsigned char evBits[EV_MAX / 8 + 1];
    unsigned char keyBits[KEY_MAX / 8 + 1];
    unsigned char absBits[ABS_MAX / 8 + 1];
    std::memset(evBits, 0, sizeof(evBits));
    std::memset(keyBits, 0, sizeof(keyBits));
    std::memset(absBits, 0, sizeof(absBits));

    if (ioctl(fd, EVIOCGBIT(0, sizeof(evBits)), evBits) < 0) {
        close(fd);
        return;
    }
    ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keyBits)), keyBits);
    ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(absBits)), absBits);

    const bool hasKey = bitSet(evBits, EV_KEY);
    const bool hasRel = bitSet(evBits, EV_REL);
    const bool hasAbs = bitSet(evBits, EV_ABS);
    if (!hasKey && !hasRel && !hasAbs) {
        close(fd);
        return;
    }

    InputDevice device;
    device.fd = fd;
    device.keyboard = hasKey;
    device.touch = hasAbs && bitSet(keyBits, BTN_TOUCH);
    device.pointer = hasRel || hasAbs;
    device.absMinX = 0;
    device.absMaxX = 0;
    device.absMinY = 0;
    device.absMaxY = 0;

    input_absinfo absInfo;
    std::memset(&absInfo, 0, sizeof(absInfo));
    if (ioctl(fd, EVIOCGABS(ABS_X), &absInfo) == 0 && absInfo.maximum > absInfo.minimum) {
        device.absMinX = absInfo.minimum;
        device.absMaxX = absInfo.maximum;
    } else if (ioctl(fd, EVIOCGABS(ABS_MT_POSITION_X), &absInfo) == 0
               && absInfo.maximum > absInfo.minimum) {
        device.absMinX = absInfo.minimum;
        device.absMaxX = absInfo.maximum;
    }
    if (ioctl(fd, EVIOCGABS(ABS_Y), &absInfo) == 0 && absInfo.maximum > absInfo.minimum) {
        device.absMinY = absInfo.minimum;
        device.absMaxY = absInfo.maximum;
    } else if (ioctl(fd, EVIOCGABS(ABS_MT_POSITION_Y), &absInfo) == 0
               && absInfo.maximum > absInfo.minimum) {
        device.absMinY = absInfo.minimum;
        device.absMaxY = absInfo.maximum;
    }

    pollfd pfd;
    pfd.fd = fd;
    pfd.events = POLLIN;
    pfd.revents = 0;

    state.devices.push_back(device);
    state.pollfds.push_back(pfd);
    std::fprintf(stderr, "[input] %s (keyboard=%d pointer=%d touch=%d)\n",
                 path, device.keyboard ? 1 : 0, device.pointer ? 1 : 0,
                 device.touch ? 1 : 0);
}

void initInput(InputState &state, int screenWidth, int screenHeight)
{
    state.screenWidth = screenWidth;
    state.screenHeight = screenHeight;

    DIR *dir = opendir("/dev/input");
    if (!dir) {
        std::fprintf(stderr, "[input] cannot open /dev/input: %s\n", std::strerror(errno));
        return;
    }

    dirent *entry = nullptr;
    while ((entry = readdir(dir)) != nullptr) {
        if (std::strncmp(entry->d_name, "event", 5) != 0)
            continue;
        std::string path = std::string("/dev/input/") + entry->d_name;
        addInputDevice(state, path.c_str());
    }
    closedir(dir);

    ImGuiIO &io = ImGui::GetIO();
    io.AddMousePosEvent(0.0f, 0.0f);
}

void shutdownInput(InputState &state)
{
    for (std::size_t i = 0; i < state.devices.size(); ++i)
        close(state.devices[i].fd);
    state.devices.clear();
    state.pollfds.clear();
}

void processInput(InputState &state, int timeoutMs)
{
    if (state.pollfds.empty()) {
        if (timeoutMs > 0)
            usleep(static_cast<useconds_t>(timeoutMs) * 1000u);
        return;
    }

    const int ready = poll(state.pollfds.data(), state.pollfds.size(), timeoutMs);
    if (ready <= 0)
        return;

    input_event events[64];
    for (std::size_t i = 0; i < state.pollfds.size(); ++i) {
        if ((state.pollfds[i].revents & POLLIN) == 0)
            continue;

        for (;;) {
            const ssize_t bytes = read(state.devices[i].fd, events, sizeof(events));
            if (bytes <= 0)
                break;

            const std::size_t count = static_cast<std::size_t>(bytes) / sizeof(input_event);
            for (std::size_t e = 0; e < count; ++e)
                handleEvent(state, state.devices[i], events[e]);
        }
    }

    // Safety net for devices that do not emit SYN_REPORT.
    flushInputFrame(state);
}

// ---------------------------------------------------------------------------
// Application
// ---------------------------------------------------------------------------

void renderFrame(EglState &egl, int width, int height, double deltaTime)
{
    ImGuiIO &io = ImGui::GetIO();
    io.DisplaySize = ImVec2(static_cast<float>(width), static_cast<float>(height));
    io.DisplayFramebufferScale = ImVec2(1.0f, 1.0f);
    io.DeltaTime = static_cast<float>(deltaTime > 0.0 ? deltaTime : 1.0 / 60.0);

    ImGui_ImplOpenGL3_NewFrame();
    ImGui::NewFrame();

    imgui_demo::DrawUi();

    ImGui::Render();

    glViewport(0, 0, width, height);
    glClearColor(0.12f, 0.12f, 0.14f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
    eglSwapBuffers(egl.display, egl.surface);
}

} // namespace

namespace imgui_demo {

int RunApplication()
{
    signal(SIGINT, onQuitSignal);
    signal(SIGTERM, onQuitSignal);

    configureFramebuffer();

    int width = 0;
    int height = 0;
    queryScreenSize(width, height);
    std::fprintf(stderr, "[fbdev] screen %dx%d\n", width, height);

    EglState egl;
    if (!initEgl(egl, width, height)) {
        shutdownEgl(egl);
        return 1;
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.ConfigWindowsMoveFromTitleBarOnly = true; // avoid accidental drags on touch
    io.BackendPlatformName = "egl_fbdev";
    io.IniFilename = nullptr;      // keep the (possibly read-only) rootfs clean
    io.MouseDrawCursor = true;     // no system cursor on fbdev
    imgui_demo::ConfigureUi();

    ImGui_ImplOpenGL3_Init("#version 100");

    InputState input;
    initInput(input, width, height);

    const double frameInterval = 1.0 / 60.0;
    double lastFrame = nowSeconds();
    double nextFrame = lastFrame;

    while (!g_quit) {
        double now = nowSeconds();
        int timeoutMs = static_cast<int>((nextFrame - now) * 1000.0);
        if (timeoutMs < 0)
            timeoutMs = 0;

        processInput(input, timeoutMs);
        if (g_quit)
            break;

        now = nowSeconds();
        if (now < nextFrame)
            continue;

        const double deltaTime = now - lastFrame;
        lastFrame = now;
        nextFrame += frameInterval;
        if (nextFrame < now)
            nextFrame = now + frameInterval;

        renderFrame(egl, width, height, deltaTime);
    }

    ImGui_ImplOpenGL3_Shutdown();
    ImGui::DestroyContext();

    shutdownInput(input);
    shutdownEgl(egl);
    return 0;
}

} // namespace imgui_demo
