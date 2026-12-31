# 串口调试助手（C++11 / CMake / Dear ImGui）

ai生成的代码应该开源，这些项目平时没空做，用ai生成，希望对大家有帮助。

> https://jakub.jankiewicz.org/blog/ai-code-open-source/

为什么不用submodule？
在中国网络环境特殊，下载东西不容易，在此批评chromium用gn下载代码特别麻烦。

基于 C++11 / CMake / Dear ImGui 的串口调试工具（界面参考 `serial_tool1.png`）。与 `qt_imgui` 不同的是：**运行时不依赖 Qt**，
可以直接在 ARM Linux（如 T527，只有 framebuffer + Mali EGL/GLES，没有 X11/Wayland）上运行。

串口访问通过 `third_party/sp`（libserialport）完成，桌面与板端使用同一套业务代码。

详细设计（ImGui 绘制原理、EGL_FBDEV 实现细节）见 [`design.md`](design.md)。

## 项目说明

本项目界面参考 **SSCOM3.2**（作者：聂小猛(丁丁)）http://mcu51.com 。

## 功能

- 自动枚举串口，选择后一键打开/关闭。
- 波特率、数据位、停止位、校验位、流控制设置，DTR/RTS 控制。
- 文本 / HEX 接收显示，接收区自动滚动，支持鼠标选中与 Ctrl+C 复制。
- 文本 / HEX 发送，可选“发送新行”，支持定时/自动循环发送。
- 多条字符串定义：每行可勾选是否按 HEX 格式发送，点击行内「发送」按钮即可发送该行。
- 文件操作：点击「打开文件」弹出文件选择框并载入输入框、发送文件、保存接收窗口内容。
- 状态栏显示收发字节数、端口状态以及 CTS/DSR/RLSD 信号。
- 串口资料页显示当前参数与检测到的串口列表。


## 后端

| 后端 | 使用场景 | 依赖 |
| --- | --- | --- |
| `WIN32_DX10` | Windows 桌面（默认） | Win32 + Direct3D 10（系统自带 `d3d10.dll`），不需要 SDL2 |
| `SDL2` | Linux 桌面开发/验证 | SDL2 + 桌面 OpenGL |
| `EGL_FBDEV` | ARM Linux 无窗口系统 | EGL + OpenGL ES 2 + `/dev/fb0` + `/dev/input/event*` |

`IMGUI_BACKEND=AUTO`（默认）时：Windows 选 `WIN32_DX10`，其他本机平台选 `SDL2`，交叉编译选 `EGL_FBDEV`。

`EGL_FBDEV` 的实现方式与 Qt 的 `eglfs_mali` 一致：`eglGetDisplay(EGL_DEFAULT_DISPLAY)`、
一个 `{width, height}` 的 fbdev native window、EGL window surface + GLES2 context，
输入直接读 evdev，因此不需要 Qt 运行环境。

## Windows 编译（Win32 + Direct3D 10）

Windows 下默认使用 `WIN32_DX10` 后端：平台层是 Dear ImGui 官方的 `imgui_impl_win32`，
渲染层是 `imgui_impl_dx10`，不依赖 SDL2 / OpenGL，也不需要额外的运行时组件。

### MSYS2

MSYS2 的 `MSYS` 环境（`/usr/bin/gcc`）也可以直接编译：

```bash
pacman -S --needed base-devel gcc cmake ninja   # 首次使用时安装
cmake -S . -B build -G Ninja
cmake --build build -j
./build/im_serial.exe
```

此时 CMake 会自动选择 `WIN32_DX10` 后端；`sp` 使用 Win32 串口 API，
并针对 `cpp11_filesystem.h` 启用 `_GNU_SOURCE` 以暴露 POSIX 接口。
该产物运行依赖 `msys-2.0.dll`，需要在 MSYS2 环境中运行。

如果需要不依赖 MSYS2 运行时的原生 Windows 可执行文件，请在 **UCRT64**（或
**MINGW64**）环境中使用 mingw-w64 工具链编译：

```bash
pacman -S --needed mingw-w64-ucrt-x86_64-gcc \
  mingw-w64-ucrt-x86_64-cmake mingw-w64-ucrt-x86_64-ninja
cmake -S . -B build-ucrt64 -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-ucrt64
build-ucrt64\im_serial.exe
```

### MinGW-w64（Qt 自带工具链）

```bat
set "PATH=D:\qt\qt-5.12.7\Tools\mingw730_64\bin;%PATH%"
cmake -S . -B build-mingw -G Ninja -DCMAKE_BUILD_TYPE=Release ^
  -DCMAKE_C_COMPILER=D:/qt/qt-5.12.7/Tools/mingw730_64/bin/x86_64-w64-mingw32-gcc.exe ^
  -DCMAKE_CXX_COMPILER=D:/qt/qt-5.12.7/Tools/mingw730_64/bin/x86_64-w64-mingw32-g++.exe
cmake --build build-mingw
build-mingw\im_serial.exe
```

说明：

- 必须先把 MinGW 的 `bin` 目录加入 `PATH`，否则 `cc1plus.exe` 找不到运行库，
  编译看起来“没有任何输出地失败”。
- MinGW 下默认 `-static`，产物 `im_serial.exe` 不依赖 `libstdc++-6.dll` /
  `libgcc_s_seh-1.dll`，可以直接拷到别的 Windows 机器运行。
- Qt 自带的 mingw730 没有 `libd3d10.a`，CMake 会自动退化为直接链接系统
  `C:\Windows\System32\d3d10.dll`。
- 程序仍带控制台窗口，方便查看 `fprintf` 日志。

### MSVC

```bat
cmake -S . -B build-msvc -A x64
cmake --build build-msvc --config Release
build-msvc\Release\im_serial.exe
```

MSVC 下编译选项带 `/utf-8`：源文件是 UTF-8 且界面文字含中文，不加会乱码。

### 中文字体

ImGui 自带字体没有中文字形，界面中文会显示成 `?????`。`demo.diff` 给
`src/demo.cpp` 的 `loadFont()` 补上了 Windows 系统字体探测（微软雅黑 `msyh.ttc`、
黑体 `simhei.ttf`、宋体 `simsun.ttc`）：

```bash
git apply demo.diff
```

也可以设置环境变量 `IMGUI_FONT=D:\path\to\font.ttf` 指定任意中文字体。

## 本机编译

```bash
cmake -S . -B build
cmake --build build -j
./build/im_serial
```

## T527 交叉编译

```bash
cmake -S . -B build-t527 -DCMAKE_TOOLCHAIN_FILE=cmake/toolchain-t527.cmake
cmake --build build-t527 -j
```

若 SDK 路径不同：

```bash
cmake -S . -B build-t527 \
  -DCMAKE_TOOLCHAIN_FILE=cmake/toolchain-t527.cmake \
  -DT527_SDK_ROOT=/path/to/OKT527-linux-sdk
```

产物为 `build-t527/im_serial`（aarch64）。拷贝到板子运行即可。

## 板端运行

1. 先停止占用 framebuffer 的程序（例如 Qt 的 eglfs 应用）。
2. 在串口/终端运行：

```bash
./im_serial
```

说明：

- 屏幕分辨率默认从 `/dev/fb0` 读取；也可用 `IMGUI_FB_WIDTH` / `IMGUI_FB_HEIGHT` 覆盖。
- 键盘鼠标/触摸屏从 `/dev/input/event*` 读取。
- 因为是 fbdev，没有系统光标，ImGui 会自己绘制鼠标指针。
- 按 `Esc` 或 `Ctrl+C` 退出。
- 如果 `/dev/input` 权限不足，需要给运行用户相应权限（或临时用 root 运行）。
- 调试触摸/输入时可用 `IMGUI_INPUT_DEBUG=1 ./im_serial` 打印原始 evdev 事件。
- 触摸设备的事件会按 `SYN_REPORT` 成帧提交（先坐标、后按键），避免部分触摸屏
  “先上报 BTN_TOUCH、后上报 X/Y” 导致窗口被误拖动。

## 触摸点击导致窗口移动（已修复）

### 现象

在 a12（T527，1280x800，触摸设备 `SHI Touch` / `/dev/input/event17`）上运行后，
点击触摸屏时整个 ImGui 窗口会跟着手指移动。

### 根因

读取触摸设备的 HID report descriptor 后确认，触摸上报字段顺序为：

```
Tip Switch (BTN_TOUCH) → Contact Identifier → X → Y
```

内核 evdev 也就按这个顺序上报：

```
EV_KEY BTN_TOUCH 1
EV_ABS ABS_X ...
EV_ABS ABS_Y ...
EV_SYN SYN_REPORT
```

旧代码收到 `BTN_TOUCH` 就立即调用 `io.AddMouseButtonEvent(0, true)`，而此时
ImGui 的鼠标坐标还是上一次的位置；随后 `ABS_X/ABS_Y` 才把坐标跳到本次点击处。
ImGui 于是认为“按住鼠标从旧位置拖到了新位置”，触发窗口拖动。

### 处理

修改 `src/platform_egl_fbdev.cpp`：

- evdev 事件先缓冲到 `SYN_REPORT`，每个 report 内**先提交坐标、再提交鼠标按键/滚轮**，
  不再在 `BTN_TOUCH` 到达时立即按下。
- 对 ABS/REL 坐标做 `clampMouse()` 边界钳制。
- 板端设置 `io.ConfigWindowsMoveFromTitleBarOnly = true`，只允许从标题栏拖动窗口，
  避免触摸抖动造成误拖。
- 增加 `IMGUI_INPUT_DEBUG` 环境变量，打印原始 evdev 事件，便于继续排查。

对应代码位置：

- `src/platform_egl_fbdev.cpp` 的 `flushInputFrame()`（按 SYN 成帧提交）
- `src/platform_egl_fbdev.cpp` 的 `handleEvent()`（坐标/按键只入缓冲）
- `src/platform_egl_fbdev.cpp` 的 `RunApplication()`（`ConfigWindowsMoveFromTitleBarOnly`）

### 验证

交叉编译并部署到 a12 后，启动日志正常：

```
[fbdev] screen 1280x800
[egl] EGL 1.4
[gles] OpenGL ES 3.2 v1.r32p0-...
[input] /dev/input/event17 (keyboard=1 pointer=1 touch=1)
```

板端旧版本会备份为 `/root/im_serial.old`，新版本为 `/root/im_serial`。

## 输入 / 显示调试方法

### 查看输入设备与能力

```bash
cat /proc/bus/input/devices

# 查看某个触摸设备的支持事件、坐标范围（事件值在测试时打印）
evtest /dev/input/event17

# 查询某个事件码是否支持
evtest --query /dev/input/event17 EV_KEY BTN_TOUCH
```

### 查看触摸 HID report descriptor

用于确认触摸事件的上报顺序：

```bash
for d in /sys/bus/hid/devices/0003:1A86:E2E4.*; do
    echo "=== $d ==="
    od -An -v -tx1 "$d/report_descriptor" | head -20
done
```

重点看 `Tip Switch`（HID usage `0x09 0x42`）是否出现在 `X`（`0x09 0x30`）、
`Y`（`0x09 0x31`）之前；若之前出现，就属于本文描述的顺序问题。

### 查看 framebuffer 信息

```bash
for f in virtual_size bits_per_pixel stride mode rotate; do
    echo -n "$f="; cat /sys/class/graphics/fb0/$f 2>/dev/null; echo
done
```

`virtual_size` 可能是双缓冲后的尺寸（例如 `1280,1600`），可见分辨率仍以
`FBIOGET_VSCREENINFO` 的 `xres/yres` 为准。本程序启动时会打印实际使用的分辨率。

### 打印应用内原始输入事件

```bash
IMGUI_INPUT_DEBUG=1 ./im_serial 2>/tmp/imgui.log
```

日志中会看到类似：

```
[input] type=1 code=330 value=1     # EV_KEY BTN_TOUCH 按下
[input] type=3 code=0 value=2048    # EV_ABS ABS_X
[input] type=3 code=1 value=1024    # EV_ABS ABS_Y
```

按 `Ctrl+C` 退出后可查看 `/tmp/imgui.log`。

### 远程部署到 a12

```bash
scp build-t527/im_serial root@a12:/root/im_serial.new
ssh root@a12 'mv -f /root/im_serial.new /root/im_serial && chmod 755 /root/im_serial'
```

部署后先停止占用 framebuffer 的 Qt/eglfs 程序，再运行 `/root/im_serial`。

## 手动选择后端

```bash
cmake -S . -B build -DIMGUI_BACKEND=WIN32_DX10 # Windows（Win32 + D3D10）
cmake -S . -B build -DIMGUI_BACKEND=SDL2       # Linux 桌面
cmake -S . -B build -DIMGUI_BACKEND=EGL_FBDEV  # 框架缓冲 + EGL/GLES
```

## 目录结构

```
CMakeLists.txt
design.md                    # 详细设计文档
cmake/toolchain-t527.cmake   # T527 aarch64 工具链
src/main.cpp                 # 入口
src/demo.cpp|h               # 串口调试助手 UI（布局、收发逻辑）
src/serial_port.cpp|h        # libserialport 封装（打开/配置/读写/信号）
src/platform_win32_dx10.cpp  # Win32 + Direct3D 10 后端（Windows）
src/platform_sdl2.cpp        # SDL2 + OpenGL 后端
src/platform_egl_fbdev.cpp   # EGL + GLES + fbdev + evdev 后端（ARM Linux）
demo.diff                    # Windows 中文字体补丁（git apply demo.diff）
third_party/imgui            # Dear ImGui
third_party/sp               # libserialport 串口库
third_party/cpp11_filesystem.h # C++11 可用的文件系统库（ghc::filesystem）
```
