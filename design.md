# im_serial 详细设计文档

本文说明工程的总体架构、Dear ImGui 的绘制原理，以及
`platform_egl_fbdev`（ARM Linux / fbdev / EGL / GLES + evdev）的实现细节。

---

## 1. 项目概述

### 1.1 目标

- 使用 C++11 + CMake 构建 Dear ImGui Demo。
- 桌面环境使用 SDL2 + 桌面 OpenGL，方便开发调试。
- ARM Linux（如 T527）上**不依赖 Qt 运行时**，直接使用 framebuffer + Mali EGL/GLES。
- 输入直接读取 Linux evdev，不依赖 X11 / Wayland / Qt。

### 1.2 后端

| 后端 | 适用环境 | 平台层 | 渲染层 |
| --- | --- | --- | --- |
| `WIN32_DX10` | Windows 桌面 | `platform_win32_dx10.cpp` + `imgui_impl_win32` | `imgui_impl_dx10` + Direct3D 10 |
| `SDL2` | 桌面（X11/Wayland） | `platform_sdl2.cpp` + `imgui_impl_sdl2` | `imgui_impl_opengl3` + 桌面 OpenGL |
| `EGL_FBDEV` | ARM Linux 无窗口系统 | `platform_egl_fbdev.cpp` + evdev | `imgui_impl_opengl3` + OpenGL ES 2 |

`IMGUI_BACKEND=AUTO` 时：Windows 选择 `WIN32_DX10`，其他本机平台选择 `SDL2`，交叉编译选择 `EGL_FBDEV`。

---

## 2. 总体架构

```
                    src/main.cpp
                         |
                  imgui_demo::RunApplication()
                         |
        +----------------+----------------+
        |                                 |
 platform_sdl2.cpp               platform_egl_fbdev.cpp
 (SDL2 window/context)           (EGL + fbdev + evdev)
        |                                 |
 imgui_impl_sdl2                 evdev input mapping
        |                                 |
        +----------------+----------------+
                         |
              Dear ImGui core (imgui.cpp 等)
                         |
             imgui_impl_opengl3 (renderer)
                         |
              OpenGL / OpenGL ES (Mali)
                         |
              framebuffer / SDL window
```

### 2.1 模块职责

| 文件 | 职责 |
| --- | --- |
| `src/main.cpp` | 程序入口，调用平台后端 |
| `src/app.h` | `RunApplication()` 接口 |
| `src/demo.cpp` / `demo.h` | 每帧构建 ImGui UI（`ShowDemoWindow`） |
| `src/platform_win32_dx10.cpp` | Win32 窗口、D3D10 设备/交换链、消息循环、帧循环（Windows） |
| `src/platform_sdl2.cpp` | SDL2 窗口、GL 上下文、事件、帧循环 |
| `src/platform_egl_fbdev.cpp` | EGL/GLES/fbdev 平台层、evdev 输入、帧循环 |
| `third_party/imgui` | Dear ImGui 1.93（core + Win32/DX10、SDL2/OpenGL3 后端） |
| `CMakeLists.txt` | 后端选择、编译选项、链接 D3D10 / EGL / GLES / Mali |

### 2.2 线程模型

整个程序是**单线程**的：

```
poll() 输入 -> 处理事件 -> ImGui::NewFrame -> 构建 UI -> ImGui::Render
           -> OpenGL 绘制 -> eglSwapBuffers
```

没有独立渲染线程、输入线程或资源加载线程。这样实现简单，也符合 ImGui 的帧式模型。

---

## 3. 构建系统设计

### 3.1 后端选择

```cmake
set(IMGUI_BACKEND "AUTO" CACHE STRING "AUTO, WIN32_DX10, SDL2 or EGL_FBDEV")
```

- `AUTO`：`WIN32` 为真时选 `WIN32_DX10`；否则 `CMAKE_CROSSCOMPILING` 为真时选
  `EGL_FBDEV`，其余选 `SDL2`。
- `WIN32_DX10`：链接 `dxgi`、`dwmapi`、`d3d10`、`d3dcompiler`。MSVC 直接用同名
  导入库；MinGW 若没有 `libd3d10.a`（Qt 自带的 mingw730 就没有），退化为直接链接
  系统 `d3d10.dll`。
- `SDL2`：`find_package(SDL2)` / `pkg-config sdl2`，链接 `OpenGL::GL`。
- `EGL_FBDEV`：查找 `EGL`、`GLESv2`、可选 `mali`，并链接。

### 3.2 imgui 静态库

`imgui` 目标始终包含：

```
imgui.cpp
imgui_demo.cpp
imgui_draw.cpp
imgui_tables.cpp
imgui_widgets.cpp
```

平台相关源文件按后端追加：

- WIN32_DX10：`backends/imgui_impl_win32.cpp` + `backends/imgui_impl_dx10.cpp`
- SDL2：`backends/imgui_impl_sdl2.cpp` + `backends/imgui_impl_opengl3.cpp`
- EGL_FBDEV：`backends/imgui_impl_opengl3.cpp`，不编译任何 ImGui 平台后端，由 `platform_egl_fbdev.cpp` 直接填充 `ImGuiIO`

### 3.3 EGL_FBDEV 编译细节

1. `target_compile_definitions(imgui PUBLIC IMGUI_IMPL_OPENGL_ES2)`
   - 让 `imgui_impl_opengl3.cpp` 按 OpenGL ES 2 编译，包含 `<GLES2/gl2.h>`。
2. `find_library(MALI_LIBRARY NAMES mali)`
   - T527 上 `libGLESv2.so` 的符号实际来自 `libmali.so`，只链 `GLESv2` 会报
     `DSO missing from command line`，因此显式链接 `libmali`。
3. 应用目标定义 `USE_OZONE`
   - Mali 的 `<EGL/eglplatform.h>` 在普通 `__unix__` 下会 `#include <X11/Xlib.h>`；
     定义 `USE_OZONE` 后改用 `intptr_t` 作为 `EGLNativeWindowType`。
   - 这正是 fbdev winsys 期望的“指针大小的句柄”，与 Qt `eglfs_mali` 的强转行为一致。

---

## 4. Dear ImGui 绘制原理

### 4.1 立即模式 GUI

Dear ImGui 是**立即模式 GUI**：

- 没有持久化的控件对象树/场景图。
- 每帧重新调用 `ImGui::Begin/Button/Text/...` 构建 UI。
- 控件函数内部直接更新当前帧的布局、ID、交互状态，并把几何图元写入 `ImDrawList`。
- 帧结束后统一输出绘制数据，交给渲染后端一次性绘制。

ImGui 自己**不做光栅化**（字体除外）：它把矩形、边框、文本、曲线等都转换成三角形，
最终得到“带纹理的三角形 + 每顶点颜色”的顶点/索引缓冲。

### 4.2 帧生命周期

```
ImGui_ImplOpenGL3_NewFrame()          // 确保加载器/设备对象就绪
ImGui::NewFrame()                     // 处理输入队列、开始新帧、更新窗口/布局
    ImGui::Begin / Text / Button ...  // 用户构建 UI，写入 ImDrawList
ImGui::Render()                       // 结束帧，合并 draw list，生成 ImDrawData
ImGui_ImplOpenGL3_RenderDrawData()    // 上传纹理、设置 GL 状态、逐命令绘制
eglSwapBuffers() / SDL_GL_SwapWindow() / IDXGISwapChain::Present()
```

平台层需要在 `NewFrame` 之前提供：

- `io.DisplaySize`：逻辑显示尺寸（像素）
- `io.DisplayFramebufferScale`：逻辑像素到帧缓冲像素的比例（普通屏幕为 1,1）
- `io.DeltaTime`：帧间隔（秒）
- 输入事件：鼠标位置、按键、滚轮、键盘、文本等

### 4.3 绘制数据模型

核心结构：

| 结构 | 含义 |
| --- | --- |
| `ImDrawList` | 一个“动态 mesh 构建器”，包含 `VtxBuffer`、`IdxBuffer`、`CmdBuffer` |
| `ImDrawVert` | 顶点：`pos`(float2) + `uv`(float2) + `col`(ImU32)，默认 20 字节 |
| `ImDrawCmd` | 一条绘制命令：裁剪矩形、索引数量、纹理 ID、回调和偏移 |
| `ImDrawData` | 一帧所有 draw list 的汇总，以及显示区域、纹理列表 |

`ImDrawCmd` 关键字段：

- `ClipRect`：裁剪矩形（ImGui 坐标系）
- `ElemCount`：本命令的索引数量
- `IdxOffset` / `VtxOffset`：在索引/顶点缓冲中的偏移
- `TextureId`：要绑定的纹理（OpenGL 后端里就是 `GLuint`）
- `UserCallback`：可选的用户回调（如切换渲染状态）

`ImDrawData` 关键字段：

- `CmdLists`：本帧的 draw list 数组
- `TotalVtxCount` / `TotalIdxCount`：顶点/索引总数
- `DisplayPos` / `DisplaySize`：构建正交投影的显示区域（单视口通常 `DisplayPos=(0,0)`）
- `FramebufferScale`：帧缓冲缩放
- `Textures`：需要创建/更新/销毁的纹理列表

### 4.4 字体图集与纹理

- ImGui 通过 `ImFontAtlas` 把字体字形光栅化到一张纹理图集里。
- 图中通常还有 1x1 白色像素，用于绘制纯色矩形。
- 从 ImGui 1.92 起引入动态纹理 `ImTextureData`：
  - 后端声明 `ImGuiBackendFlags_RendererHasTextures`
  - 在 `RenderDrawData` 时遍历 `ImDrawData::Textures`
  - 根据 `WantCreate / WantUpdates / WantDestroy` 创建、更新、销毁 GPU 纹理
- OpenGL 后端把 `ImTextureID` 直接当作 `GLuint` 纹理 ID 使用。

### 4.5 OpenGL3 渲染后端

`imgui_impl_opengl3.cpp` 的主要步骤：

#### 1）初始化

- 检查 GLSL 版本，选择对应 shader。
- 创建 shader program、VBO、IBO（桌面 GL 还会创建 VAO）。
- 设置后端能力标志，例如：
  - `ImGuiBackendFlags_RendererHasVtxOffset`（桌面 GL 3.2+，支持 64K+ 顶点）
  - `ImGuiBackendFlags_RendererHasTextures`（支持动态字体纹理）

#### 2）着色器

顶点着色器（GLSL 120 / 130 / ES 300 / 410 各版本）：

```glsl
uniform mat4 ProjMtx;
in vec2 Position;
in vec2 UV;
in vec4 Color;
out vec2 Frag_UV;
out vec4 Frag_Color;

void main()
{
    Frag_UV = UV;
    Frag_Color = Color;
    gl_Position = ProjMtx * vec4(Position.xy, 0, 1);
}
```

片元着色器：

```glsl
uniform sampler2D Texture;
in vec2 Frag_UV;
in vec4 Frag_Color;
out vec4 Out_Color;

void main()
{
    Out_Color = Frag_Color * texture(Texture, Frag_UV.st);
}
```

本工程在板端使用 `ImGui_ImplOpenGL3_Init("#version 100")`：

- 请求 OpenGL ES 2 上下文（`EGL_CONTEXT_CLIENT_VERSION = 2`）。
- GLSL 100 走 GLSL 120 风格的 ES2 shader：
  `attribute/varying/gl_FragColor`，片元精度 `mediump float`。

#### 3）顶点属性布局

| 属性 | 类型 | 偏移 |
| --- | --- | --- |
| `Position` | `vec2` (float) | `offsetof(ImDrawVert, pos)` |
| `UV` | `vec2` (float) | `offsetof(ImDrawVert, uv)` |
| `Color` | `vec4` (unsigned byte, normalized) | `offsetof(ImDrawVert, col)` |

#### 4）正交投影

```
L = DisplayPos.x
R = DisplayPos.x + DisplaySize.x
T = DisplayPos.y
B = DisplayPos.y + DisplaySize.y

ProjMtx =
| 2/(R-L)   0         0   (R+L)/(L-R) |
| 0         2/(T-B)   0   (T+B)/(B-T) |
| 0         0        -1   0           |
| 0         0         0   1           |
```

它把 ImGui 的“左上角原点、Y 向下”的二维坐标映射到 NDC。

#### 5）渲染状态

每帧设置：

- 开启混合：`GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA`（分离 alpha）
- 关闭深度测试、面剔除、模板测试
- 开启裁剪测试（scissor）
- `glViewport(0, 0, fb_width, fb_height)`

#### 6）上传顶点/索引

- 每个 `ImDrawList` 的顶点/索引使用 `glBufferData(..., GL_STREAM_DRAW)` 上传。
- 面片数据量变化时重新分配缓冲，否则复用。

#### 7）逐命令绘制

对每个 `ImDrawCmd`：

1. 处理 `UserCallback`（若有）。
2. 根据 `ClipRect` 计算 scissor，并做 Y 翻转：
   ```cpp
   scissor_x = clip_min.x - DisplayPos.x
   scissor_y = fb_height - (clip_max.y - DisplayPos.y)
   ```
3. 跳过空矩形。
4. 绑定 `TextureId`。
5. 调用：
   - `glDrawElements`；或
   - 桌面 GL 3.2+ 且 `VtxOffset != 0` 时调用 `glDrawElementsBaseVertex`。
6. 索引类型由 `sizeof(ImDrawIdx)` 决定（默认 16 位）。

#### 8）状态保存/恢复

`RenderDrawData` 会备份并恢复大量 GL 状态（program、texture、sampler、VBO、VAO、
blend、scissor、viewport 等），避免污染调用方的 GL 状态。

### 4.6 坐标与裁剪

- ImGui 坐标原点在左上角，Y 向下。
- OpenGL 的 framebuffer 原点在左下角，因此 scissor 需要做 Y 翻转。
- `DisplayFramebufferScale` 用于高 DPI：逻辑坐标乘以该比例得到真实像素。
- 本工程 fbdev 后端固定 `FramebufferScale = (1,1)`、`DisplayPos = (0,0)`。

---

## 5. `platform_egl_fbdev` 实现细节

文件：`src/platform_egl_fbdev.cpp`

### 5.1 数据结构

```cpp
struct FbdevWindow {          // Mali fbdev winsys 的 native window
    unsigned short width;
    unsigned short height;
};

struct EglState {             // EGL 资源
    EGLDisplay display;
    EGLSurface surface;
    EGLContext context;
    EGLConfig  config;
    FbdevWindow window;
};

struct InputDevice {          // 一个打开的 /dev/input/eventX
    int fd;
    bool pointer;
    bool touch;
    bool keyboard;
    int absMinX, absMaxX;
    int absMinY, absMaxY;
};

struct InputState {           // 全局输入状态
    std::vector<InputDevice> devices;
    std::vector<pollfd> pollfds;
    float mouseX, mouseY;
    float wheelDelta;
    bool shift;
    bool posDirty;
    bool buttonDown[5];
    bool buttonSubmitted[5];
    int screenWidth, screenHeight;
};
```

`g_quit` 是 `volatile sig_atomic_t`，由 SIGINT/SIGTERM 处理器置位。

### 5.2 启动流程

```
RunApplication()
  ├─ signal(SIGINT/SIGTERM)
  ├─ configureFramebuffer()
  ├─ queryScreenSize()
  ├─ initEgl()
  ├─ ImGui::CreateContext()
  ├─ ImGui_ImplOpenGL3_Init("#version 100")
  ├─ initInput()
  └─ 主循环
```

### 5.3 framebuffer 配置

`configureFramebuffer()` 参考 Qt `eglfs_mali`：

```cpp
ioctl(fd, FBIOGET_VSCREENINFO, &vinfo);
vinfo.bits_per_pixel = 32;
vinfo.red.length = 8;   vinfo.red.offset   = 16;
vinfo.green.length = 8; vinfo.green.offset = 8;
vinfo.blue.length = 8;  vinfo.blue.offset  = 0;
vinfo.transp.length = 8; vinfo.transp.offset = 24;
ioctl(fd, FBIOPUT_VSCREENINFO, &vinfo);
```

即 BGRA 字节序（小端下为 ARGB8888）。失败只打印警告，不阻止启动。

### 5.4 屏幕尺寸

`queryScreenSize()` 的优先级：

1. 环境变量 `IMGUI_FB_WIDTH` / `IMGUI_FB_HEIGHT`
2. `/dev/fb0` 的 `FBIOGET_VSCREENINFO` 中的 `xres/yres`（可见区域）
3. 默认 `1280x720`
4. 限制到 `unsigned short` 范围（`FbdevWindow` 字段类型）

注意 `/sys/class/graphics/fb0/virtual_size` 可能是双缓冲后的虚拟尺寸，
例如 `1280,1600`，不能直接当作可见分辨率。

### 5.5 EGL 初始化

`initEgl()`：

1. `eglGetDisplay(EGL_DEFAULT_DISPLAY)`：由 Mali fbdev winsys 接管。
2. `eglInitialize()`。
3. `chooseConfig()`：依次尝试三组配置，直到成功：
   - RGBA8888 + 无深度/模板
   - RGB888 + 无 alpha
   - 最小配置（仅 WINDOW_BIT + ES2）
4. 构造 `FbdevWindow`，填入宽高。
5. `eglCreateWindowSurface(display, config, (EGLNativeWindowType)&window, nullptr)`。
6. `eglBindAPI(EGL_OPENGL_ES_API)`。
7. `eglCreateContext(..., EGL_CONTEXT_CLIENT_VERSION = 2, ...)`。
8. `eglMakeCurrent()`。
9. 打印 `GL_VERSION`。
10. `eglSwapInterval(display, 1)`（fbdev 驱动可能忽略）。

关键点：

- Mali fbdev winsys 不使用 X11/Wayland 窗口，而是把
  `struct { unsigned short width, height; }` 的地址强转成 `EGLNativeWindowType`。
- `EGLNativeWindowType` 在 `USE_OZONE` 下为 `intptr_t`，与指针大小一致。
- 每帧通过 `eglSwapBuffers()` 提交，驱动负责 framebuffer 显示/翻转。

### 5.6 输入设备发现

`initInput()`：

1. 遍历 `/dev/input/event*`。
2. `addInputDevice()` 对每个设备：
   - `open(O_RDONLY | O_NONBLOCK | O_CLOEXEC)`
   - `EVIOCGBIT(0, ...)` 获取支持的事件类型
   - `EVIOCGBIT(EV_KEY/EV_ABS, ...)` 获取按键/绝对轴位图
   - 若既无 `EV_KEY`、也无 `EV_REL`、`EV_ABS`，关闭并跳过
     （可过滤掉很多 gpadc 之类的设备）
   - 通过 `EVIOCGABS(ABS_X/ABS_Y)` 或 `ABS_MT_POSITION_X/Y` 读取坐标范围
   - 分类标记：`keyboard`、`pointer`、`touch`
3. 将 fd 加入 `pollfds`，供主循环 `poll()`。

### 5.7 evdev 事件处理

| evdev 事件 | 处理 |
| --- | --- |
| `EV_KEY` | 鼠标按键 / 键盘键 / 文本输入 / ESC 退出 |
| `EV_REL` | 相对鼠标移动、滚轮 |
| `EV_ABS` | 绝对坐标（触摸屏/绝对鼠标） |
| `EV_SYN` + `SYN_REPORT` | 提交这一批事件到 ImGui |

鼠标按键映射：

| evdev | ImGui 按钮 |
| --- | --- |
| `BTN_LEFT` / `BTN_TOUCH` | 0（左键/触摸） |
| `BTN_RIGHT` | 1 |
| `BTN_MIDDLE` | 2 |
| `BTN_SIDE` | 3 |
| `BTN_EXTRA` | 4 |

绝对坐标转换：

```
mouseX = (value - absMinX) * screenWidth  / (absMaxX - absMinX)
mouseY = (value - absMinY) * screenHeight / (absMaxY - absMinY)
```

然后 `clampMouse()` 限制在屏幕范围内。

键盘处理：

- `mapKey()`：evdev keycode → `ImGuiKey`。
- `keyToChar()`：按 Shift 状态生成 ASCII 字符。
- `io.AddKeyEvent()` + `io.AddInputCharactersUTF8()`。
- `KEY_ESC` 按下时请求退出。

### 5.8 按 `SYN_REPORT` 成帧提交（关键设计）

输入处理不是“收到一个事件就立刻调用 ImGui API”，而是：

```
EV_ABS/EV_REL  -> 更新 mouseX/mouseY，标记 posDirty
EV_KEY         -> 更新 buttonDown[]，更新 shift/键盘/文本
SYN_REPORT     -> flushInputFrame()
```

`flushInputFrame()` 的顺序固定为：

1. 如果有位置变化，先 `AddMousePosEvent()`
2. 再提交发生变化的鼠标按键 `AddMouseButtonEvent()`
3. 最后提交滚轮 `AddMouseWheelEvent()`

同时在 `processInput()` 末尾再调用一次 `flushInputFrame()`，作为不发送
`SYN_REPORT` 的设备的兜底。

#### 为什么必须这样

a12 上的触摸设备 `SHI Touch` 的 HID report descriptor 字段顺序是：

```
Tip Switch (BTN_TOUCH) → Contact ID → X → Y
```

内核 evdev 因而先上报 `BTN_TOUCH`，再上报 `ABS_X/ABS_Y`。如果收到
`BTN_TOUCH` 就立即按下鼠标，ImGui 会先在“上一次光标位置”按下，再看到坐标跳变，
从而认为用户正在拖动窗口，表现为“点一下屏幕整个窗口就跟着移动”。

成帧缓冲后，保证同一批事件里**坐标先于按键**提交，问题消失。
另外板端设置：

```cpp
io.ConfigWindowsMoveFromTitleBarOnly = true;
```

只允许从标题栏拖动窗口，进一步避免触摸抖动导致误拖。

### 5.9 主循环与时序

```cpp
const double frameInterval = 1.0 / 60.0;
double lastFrame = nowSeconds();
double nextFrame = lastFrame;

while (!g_quit) {
    // 1. 计算距离下一帧还有多久，作为 poll 超时
    int timeoutMs = (nextFrame - now) * 1000;

    // 2. poll 输入设备，超时则休眠，避免忙等
    processInput(input, timeoutMs);

    // 3. 未到下一帧就继续等
    if (now < nextFrame)
        continue;

    // 4. 计算 dt，推进下一帧时间（带追帧保护）
    double deltaTime = now - lastFrame;
    nextFrame += frameInterval;
    if (nextFrame < now)
        nextFrame = now + frameInterval;

    // 5. 渲染
    renderFrame(egl, width, height, deltaTime);
}
```

特点：

- 目标 60 FPS，使用 `CLOCK_MONOTONIC`。
- `poll()` 超时即“睡到下一帧”，CPU 占用低。
- 如果处理输入耗时过长，`nextFrame` 会重置，避免无限追帧。

### 5.10 单帧渲染

`renderFrame()`：

```cpp
// 平台数据
io.DisplaySize = ImVec2(width, height);
io.DisplayFramebufferScale = ImVec2(1, 1);
io.DeltaTime = deltaTime;

// ImGui 帧
ImGui_ImplOpenGL3_NewFrame();
ImGui::NewFrame();
imgui_demo::DrawUi();          // ShowDemoWindow
ImGui::Render();

// OpenGL 绘制
glViewport(0, 0, width, height);
glClearColor(0.12f, 0.12f, 0.14f, 1.0f);
glClear(GL_COLOR_BUFFER_BIT);
ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());

// 提交 framebuffer
eglSwapBuffers(egl.display, egl.surface);
```

### 5.11 ImGui 上下文配置

```cpp
ImGui::CreateContext();
ImGuiIO &io = ImGui::GetIO();

io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
io.ConfigWindowsMoveFromTitleBarOnly = true; // 触摸防误拖
io.BackendPlatformName = "egl_fbdev";
io.IniFilename = nullptr;                    // 避免写只读根文件系统
io.MouseDrawCursor = true;                   // fbdev 无系统光标
ImGui::StyleColorsDark();
```

### 5.12 退出与资源释放

触发退出的方式：

- 触摸/键盘 `Esc`
- `SIGINT` / `SIGTERM`（例如串口 `Ctrl+C`）

释放顺序：

```
ImGui_ImplOpenGL3_Shutdown()
ImGui::DestroyContext()
shutdownInput()        // close 所有 event fd
shutdownEgl()          // eglMakeCurrent(NO...) -> destroy context/surface -> eglTerminate
```

### 5.13 环境变量

| 变量 | 作用 |
| --- | --- |
| `IMGUI_FB_WIDTH` | 覆盖屏幕宽度 |
| `IMGUI_FB_HEIGHT` | 覆盖屏幕高度 |
| `IMGUI_INPUT_DEBUG=1` | 打印原始 evdev 事件到 stderr |

日志前缀：

- `[fbdev]`：framebuffer / 屏幕尺寸
- `[egl]` / `[gles]`：EGL / OpenGL ES 信息
- `[input]`：输入设备与事件

### 5.14 局限与扩展点

当前实现的边界：

- 只使用主触摸点，不处理完整多点触控手势。
- 不做触摸坐标旋转/翻转校准；若屏幕旋转，需要增加 X/Y 交换或取反。
- 输入设备只在启动时枚举，运行中不处理热插拔。
- 没有 DPI 缩放，`DisplayFramebufferScale` 固定为 1。
- 没有 EGL 上下文丢失恢复逻辑。
- `eglSwapInterval` 可能被 fbdev 驱动忽略，实际帧率取决于驱动。
- 仅支持 fbdev，不覆盖 DRM/KMS；部分新平台只有 KMS 时需另写 winsys。

可扩展方向：

- 增加 `IMGUI_TOUCH_ROTATE=0/90/180/270`、`IMGUI_TOUCH_INVERT_X/Y`。
- 使用 `libinput` 替代手写 evdev，获得热插拔和更完整的触摸语义。
- 增加 DRM/KMS + GBM 后端。
- 增加多线程渲染/资源加载（ImGui 官方示例有相关模式）。

---

## 6. SDL2 后端（桌面）

`platform_sdl2.cpp` 作为对照实现：

- `SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER)`
- 请求 OpenGL 3.0 Core + `#version 130`
- `SDL_CreateWindow` + `SDL_GL_CreateContext`
- `ImGui_ImplSDL2_InitForOpenGL` / `ImGui_ImplOpenGL3_Init`
- 事件循环：`SDL_PollEvent` → `ImGui_ImplSDL2_ProcessEvent`
- 使用 `SDL_GL_GetDrawableSize` 设置 viewport，`SDL_GL_SwapWindow` 提交
- 平台数据（`DisplaySize`、`DeltaTime`、鼠标等）由 `ImGui_ImplSDL2_NewFrame()` 填充

它只用于桌面开发验证，不是 ARM 板端运行路径。

---

## 7. 关键流程时序

### 7.1 启动

```
main
 └─ RunApplication
     ├─ configureFramebuffer   (FBIOGET/PUT_VSCREENINFO)
     ├─ queryScreenSize        (env 或 /dev/fb0)
     ├─ initEgl                (display/config/surface/context/makeCurrent)
     ├─ CreateContext          (ImGui)
     ├─ ImGui_ImplOpenGL3_Init ("#version 100")
     └─ initInput              (枚举 /dev/input/event*)
```

### 7.2 单帧

```
poll(timeout=到下一帧)
 └─ read(evdev...)
     └─ handleEvent
         ├─ EV_ABS/EV_REL -> 更新坐标, posDirty=true
         ├─ EV_KEY        -> 按键/键盘/文本
         └─ SYN_REPORT    -> flushInputFrame: 坐标 -> 按键 -> 滚轮
ImGui_ImplOpenGL3_NewFrame
ImGui::NewFrame
DrawUi (ShowDemoWindow)
ImGui::Render
glClear + ImGui_ImplOpenGL3_RenderDrawData
eglSwapBuffers
```

---

## 8. 错误处理策略

- framebuffer 打不开或 ioctl 失败：打印警告，继续尝试启动。
- 屏幕尺寸读取失败：使用默认值。
- EGL 初始化失败：打印错误码并退出（返回 1）。
- 输入设备打开失败：跳过该设备，程序继续运行。
- `poll/read` 出错：忽略本次，后续继续。
- 退出信号只置位 `g_quit`，主循环在下一次检查时安全退出。

---

## 9. 参考资料

- Dear ImGui `docs/BACKENDS.md`、`docs/FAQ.md`
- `backends/imgui_impl_opengl3.cpp` 源码
- Qt 5.12 `eglfs_mali`（`qeglfsmaliintegration.cpp`）
- Linux `evdev` / `fbdev` 内核接口
- Mali EGL fbdev winsys 行为
