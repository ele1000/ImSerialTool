// Serial port debugging assistant UI.
//
// The layout mirrors the classic "串口调试助手" from serial_tool.png:
//   - large receive area on the left
//   - multi-string definition / port info tabs on the right
//   - file + port toolbars
//   - serial settings, send box and log at the bottom
//   - status bar with counters and modem signals

#include "demo.h"
#include "serial_port.h"

#include "imgui.h"
#include "cpp11_filesystem.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace fs = ghc::filesystem;

namespace imgui_demo {
namespace {

const int kMaxRxBytes = 512 * 1024;

struct MultiEntry {
    bool hex;
    char text[256];
};

struct FileListItem {
    bool isDir;
    std::string name;
};

struct UiState {
    serialtool::SerialPort port;
    serialtool::PortConfig config;

    std::vector<std::string> ports;
    int portIndex = -1;
    bool portsDirty = true;

    std::vector<unsigned char> rxRaw;
    std::string rxDisplay;
    std::vector<char> rxBuffer;
    std::size_t displayBytes = 0;
    bool hexDisplay = false;
    unsigned long rxCount = 0;
    unsigned long rxRevision = 0;
    unsigned long rxSeenRevision = 0;
    bool rxWidgetActive = false;
    bool rxWidgetHovered = false;

    char sendText[8192] = "";
    bool hexSend = false;
    bool sendNewline = true;
    unsigned long txCount = 0;

    bool autoSend = false;
    int autoIntervalMs = 1000;
    double lastAutoSend = 0.0;

    char filename[512] = "serial_log.txt";

    char fileDialogDir[1024] = ".";
    char fileDialogSelected[256] = "";
    bool fileDialogDirty = true;
    std::vector<FileListItem> fileList;

    bool dtr = false;
    bool rts = false;
    bool cts = false;
    bool dsr = false;
    bool dcd = false;

    bool showSide = true;

    std::vector<MultiEntry> multi;

    std::string status = "就绪";
    std::string log;
};

UiState g;

// ---------------------------------------------------------------------------
// Fonts / style
// ---------------------------------------------------------------------------

bool fileExists(const char *path)
{
    if (!path || !*path)
        return false;
    std::FILE *file = std::fopen(path, "rb");
    if (!file)
        return false;
    std::fclose(file);
    return true;
}

void loadFont()
{
    ImGuiIO &io = ImGui::GetIO();

    // Windows built-in CJK fonts: Microsoft YaHei / SimHei / SimSun.
    // (The default ImGui font has no CJK glyphs, so Chinese labels would
    //  otherwise render as "?????".)
    static std::string windowsFonts[3];
#if defined(_WIN32) || defined(__CYGWIN__) || defined(__MSYS__)
    const char *windir = std::getenv("WINDIR");
    if (!windir || !*windir)
        windir = "C:\\Windows";
    const std::string fontDir = std::string(windir) + "\\Fonts\\";
    windowsFonts[0] = fontDir + "msyh.ttc";
    windowsFonts[1] = fontDir + "simhei.ttf";
    windowsFonts[2] = fontDir + "simsun.ttc";
#endif

    // Order: IMGUI_FONT env var > Windows system fonts > Linux/Android CJK fonts.
    std::vector<const char *> candidates;
    candidates.push_back(std::getenv("IMGUI_FONT"));
#if defined(_WIN32) || defined(__CYGWIN__) || defined(__MSYS__)
    for (int i = 0; i < 3; ++i)
        candidates.push_back(windowsFonts[i].c_str());
#endif
    candidates.push_back("/usr/share/fonts/truetype/droid/DroidSansFallbackFull.ttf");
    candidates.push_back("/usr/share/fonts/truetype/wqy/wqy-microhei.ttc");
    candidates.push_back("/usr/share/fonts/truetype/wqy/wqy-zenhei.ttc");
    candidates.push_back("/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc");
    candidates.push_back("/usr/share/fonts/truetype/noto/NotoSansCJK-Regular.ttc");
    candidates.push_back("/usr/share/fonts/truetype/arphic/uming.ttc");
    candidates.push_back("/system/fonts/NotoSansCJK-Regular.ttc");
    ImFontConfig config;
    config.OversampleH = 1;
    config.OversampleV = 1;
    config.PixelSnapH = true;

    for (const char *path : candidates) {
        if (!fileExists(path))
            continue;
        if (io.Fonts->AddFontFromFileTTF(
                path, 16.0f, &config,
                io.Fonts->GetGlyphRangesChineseSimplifiedCommon()))
            return;
    }

    io.Fonts->AddFontDefault();
}

void initializeState()
{
    // Stable buffer used by the read-only receive InputText. Reserving up
    // front guarantees the pointer stays valid while the user is selecting.
    g.rxBuffer.reserve(static_cast<std::size_t>(kMaxRxBytes) * 4 + 64);

    g.multi.clear();
    const char *seeds[] = {
        "EB 90 03 20 00 00 05 79 19 02 01",
        "EB 97 00 00 46 02 00 01 FF",
        "EB 97 00 00 55 03 00 00 00",
        "EB 97 00 00 44 01 00 FF",
        "EB 97 00 00 78 01 00 FF",
    };
    for (const char *seed : seeds) {
        MultiEntry entry;
        entry.hex = true;
        std::snprintf(entry.text, sizeof(entry.text), "%s", seed);
        g.multi.push_back(entry);
    }
}

// ---------------------------------------------------------------------------
// Receive / send helpers
// ---------------------------------------------------------------------------

void appendRxDisplay(const unsigned char *data, std::size_t count)
{
    g.rxDisplay.reserve(g.rxDisplay.size() + count * 3);
    for (std::size_t i = 0; i < count; ++i) {
        const unsigned char byte = data[i];
        if (g.hexDisplay) {
            char hex[8];
            std::snprintf(hex, sizeof(hex), "%02X", byte);
            g.rxDisplay += hex;
            ++g.displayBytes;
            g.rxDisplay += (g.displayBytes % 16 == 0) ? '\n' : ' ';
        } else if (byte == '\r') {
            continue;
        } else if (byte == '\n') {
            g.rxDisplay += '\n';
        } else if (byte == '\t') {
            g.rxDisplay += "    ";
        } else if (byte < 0x20 || byte == 0x7f) {
            g.rxDisplay += '.';
        } else {
            g.rxDisplay += static_cast<char>(byte);
        }
    }
    ++g.rxRevision;
}

void rebuildRxDisplay()
{
    g.rxDisplay.clear();
    g.displayBytes = 0;
    if (!g.rxRaw.empty())
        appendRxDisplay(g.rxRaw.data(), g.rxRaw.size());
    ++g.rxRevision;
}

void appendRx(const unsigned char *data, std::size_t count)
{
    g.rxRaw.insert(g.rxRaw.end(), data, data + count);
    if (g.rxRaw.size() > static_cast<std::size_t>(kMaxRxBytes)) {
        const std::size_t drop = g.rxRaw.size() - kMaxRxBytes / 2;
        g.rxRaw.erase(g.rxRaw.begin(), g.rxRaw.begin() + drop);
        rebuildRxDisplay();
    } else {
        appendRxDisplay(data, count);
    }
}

void logLine(const std::string &message)
{
    char line[512];
    std::snprintf(line, sizeof(line), "[%7.2f] %s\n", ImGui::GetTime(),
                  message.c_str());
    g.log += line;
    if (g.log.size() > 8000)
        g.log.erase(0, g.log.size() - 4000);
}

void setStatus(const std::string &message)
{
    g.status = message;
    logLine(message);
}

bool parseHex(const char *text, std::vector<unsigned char> &out)
{
    out.clear();
    int high = -1;
    for (const char *p = text; *p; ++p) {
        const char c = *p;
        int value = -1;
        if (c >= '0' && c <= '9')
            value = c - '0';
        else if (c >= 'a' && c <= 'f')
            value = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F')
            value = c - 'A' + 10;
        else if (c == ' ' || c == ',' || c == '-' || c == ':' || c == ';'
                 || c == '\t' || c == '\r' || c == '\n' || c == 'x' || c == 'X')
            continue;
        else
            return false;

        if (high < 0) {
            high = value;
        } else {
            out.push_back(static_cast<unsigned char>((high << 4) | value));
            high = -1;
        }
    }
    return high < 0 && !out.empty();
}

bool sendBytes(const unsigned char *data, std::size_t count)
{
    if (!g.port.isOpen()) {
        setStatus("串口未打开");
        return false;
    }
    if (count == 0)
        return true;

    std::size_t sent = 0;
    while (sent < count) {
        std::string error;
        const int written = g.port.write(
            data + sent, static_cast<int>(count - sent), &error);
        if (written <= 0) {
            setStatus("发送失败: " + error);
            return false;
        }
        sent += static_cast<std::size_t>(written);
    }
    g.txCount += static_cast<unsigned long>(count);
    return true;
}

void sendCurrentText()
{
    std::vector<unsigned char> data;
    if (g.hexSend) {
        if (!parseHex(g.sendText, data)) {
            setStatus("HEX 格式错误");
            return;
        }
    } else {
        const std::size_t length = std::strlen(g.sendText);
        data.assign(g.sendText, g.sendText + length);
        if (g.sendNewline) {
            data.push_back('\r');
            data.push_back('\n');
        }
    }
    if (sendBytes(data.data(), data.size()))
        setStatus("发送完成");
}

void sendMultiEntry(const MultiEntry &entry)
{
    if (entry.hex) {
        std::vector<unsigned char> data;
        if (!parseHex(entry.text, data)) {
            setStatus("HEX 格式错误");
            return;
        }
        if (sendBytes(data.data(), data.size()))
            setStatus("发送完成");
        return;
    }

    std::string text(entry.text);
    if (g.sendNewline)
        text += "\r\n";
    if (sendBytes(reinterpret_cast<const unsigned char *>(text.data()),
                  text.size()))
        setStatus("发送完成");
}

// ---------------------------------------------------------------------------
// Files
// ---------------------------------------------------------------------------

void loadFileIntoEditor()
{
    std::ifstream file(g.filename, std::ios::binary);
    if (!file) {
        setStatus("打开文件失败");
        return;
    }
    std::string content((std::istreambuf_iterator<char>(file)),
                        std::istreambuf_iterator<char>());
    const std::size_t capacity = sizeof(g.sendText) - 1;
    if (content.size() > capacity)
        content.resize(capacity);
    std::memcpy(g.sendText, content.data(), content.size());
    g.sendText[content.size()] = '\0';
    setStatus("已打开文件");
}

void sendFile()
{
    std::ifstream file(g.filename, std::ios::binary);
    if (!file) {
        setStatus("打开文件失败");
        return;
    }
    std::vector<unsigned char> content((std::istreambuf_iterator<char>(file)),
                                       std::istreambuf_iterator<char>());
    if (sendBytes(content.data(), content.size()))
        setStatus("文件发送完成");
}

void saveWindow()
{
    std::ofstream file(g.filename, std::ios::binary | std::ios::trunc);
    if (!file) {
        setStatus("保存文件失败");
        return;
    }
    file.write(g.rxDisplay.data(), static_cast<std::streamsize>(g.rxDisplay.size()));
    setStatus("窗口内容已保存");
}

// ---------------------------------------------------------------------------
// File dialog
// ---------------------------------------------------------------------------

std::string joinPath(const std::string &dir, const std::string &name)
{
    return (fs::path(dir) / name).string();
}

void refreshFileList()
{
    g.fileList.clear();

    const fs::path directory(g.fileDialogDir[0] ? g.fileDialogDir : ".");
    std::error_code ec;
    fs::directory_iterator iterator(directory, ec);
    const fs::directory_iterator end;

    while (!ec && iterator != end) {
        const fs::directory_entry &entry = *iterator;
        const std::string name = entry.path().filename().string();
        if (!name.empty() && name != ".") {
            std::error_code typeError;
            const bool isDir = entry.is_directory(typeError);
            g.fileList.push_back({isDir, name});
        }
        iterator.increment(ec);
    }

    std::sort(g.fileList.begin(), g.fileList.end(),
              [](const FileListItem &a, const FileListItem &b) {
                  if (a.isDir != b.isDir)
                      return a.isDir;
                  return a.name < b.name;
              });
}

void fileDialogEnterDir(const std::string &name)
{
    const fs::path current(g.fileDialogDir[0] ? g.fileDialogDir : ".");
    fs::path next = (name == "..") ? current.parent_path() : (current / name);
    if (next.empty())
        next = ".";

    const std::string text = next.string();
    std::snprintf(g.fileDialogDir, sizeof(g.fileDialogDir), "%s", text.c_str());
    g.fileDialogSelected[0] = '\0';
    g.fileDialogDirty = true;
}

void fileDialogOpenFile(const std::string &name)
{
    const std::string full = joinPath(g.fileDialogDir, name);
    std::snprintf(g.filename, sizeof(g.filename), "%s", full.c_str());
    loadFileIntoEditor();
    ImGui::CloseCurrentPopup();
}

void drawFileDialog()
{
    if (!ImGui::BeginPopupModal("打开文件", nullptr,
                                ImGuiWindowFlags_AlwaysAutoResize))
        return;

    if (g.fileDialogDirty) {
        refreshFileList();
        g.fileDialogDirty = false;
    }

    ImGui::TextUnformatted("目录");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(540.0f);
    if (ImGui::InputText("##filedir", g.fileDialogDir, sizeof(g.fileDialogDir),
                         ImGuiInputTextFlags_EnterReturnsTrue))
        g.fileDialogDirty = true;
    ImGui::SameLine();
    if (ImGui::Button("上级"))
        fileDialogEnterDir("..");

    ImGui::BeginChild("##filelist", ImVec2(640.0f, 320.0f),
                      ImGuiChildFlags_Borders, 0);
    ImGui::Selectable("..##parent");
    if (ImGui::IsItemHovered()
        && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
        fileDialogEnterDir("..");

    for (const FileListItem &item : g.fileList) {
        ImGui::PushID(item.name.c_str());
        const bool selected = (g.fileDialogSelected == item.name);
        const std::string label =
            item.isDir ? "[DIR] " + item.name : item.name;
        if (ImGui::Selectable(label.c_str(), selected))
            std::snprintf(g.fileDialogSelected, sizeof(g.fileDialogSelected),
                          "%s", item.name.c_str());
        if (ImGui::IsItemHovered()
            && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            if (item.isDir)
                fileDialogEnterDir(item.name);
            else
                fileDialogOpenFile(item.name);
        }
        ImGui::PopID();
    }
    ImGui::EndChild();

    ImGui::Text("已选择: %s",
                g.fileDialogSelected[0] ? g.fileDialogSelected : "(无)");

    const bool canOpen = g.fileDialogSelected[0] != '\0';
    if (!canOpen)
        ImGui::BeginDisabled();
    if (ImGui::Button("打开", ImVec2(90.0f, 0.0f)) && canOpen) {
        bool isDir = false;
        for (const FileListItem &item : g.fileList) {
            if (item.name == g.fileDialogSelected) {
                isDir = item.isDir;
                break;
            }
        }
        if (isDir)
            fileDialogEnterDir(g.fileDialogSelected);
        else
            fileDialogOpenFile(g.fileDialogSelected);
    }
    if (!canOpen)
        ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("取消", ImVec2(90.0f, 0.0f)))
        ImGui::CloseCurrentPopup();

    ImGui::EndPopup();
}

// ---------------------------------------------------------------------------
// Port handling
// ---------------------------------------------------------------------------

void refreshPorts()
{
    g.ports = serialtool::SerialPort::listPorts();
    g.portsDirty = false;
    if (g.ports.empty()) {
        g.portIndex = -1;
        return;
    }
    if (g.portIndex < 0 || g.portIndex >= static_cast<int>(g.ports.size()))
        g.portIndex = 0;
}

const char *currentPortName()
{
    if (g.portIndex >= 0 && g.portIndex < static_cast<int>(g.ports.size()))
        return g.ports[g.portIndex].c_str();
    if (!g.ports.empty())
        return g.ports.front().c_str();
    return "";
}

void togglePort()
{
    if (g.port.isOpen()) {
        g.port.close();
        g.cts = g.dsr = g.dcd = false;
        setStatus("串口已关闭");
        return;
    }

    if (g.portsDirty)
        refreshPorts();

    const char *name = currentPortName();
    if (!name || !*name) {
        setStatus("未发现可用串口");
        return;
    }

    std::string error;
    if (!g.port.open(name, g.config, &error)) {
        setStatus("打开失败: " + error);
        return;
    }
    g.port.setDtr(g.dtr);
    g.port.setRts(g.rts);
    g.rxCount = 0;
    g.txCount = 0;
    setStatus(std::string("已打开 ") + name);
}

void applyConfigIfOpen()
{
    if (!g.port.isOpen())
        return;
    std::string error;
    if (!g.port.applyConfig(g.config, &error))
        setStatus("配置失败: " + error);
    g.port.setDtr(g.dtr);
    g.port.setRts(g.rts);
}

void pollSerial()
{
    if (!g.port.isOpen())
        return;

    unsigned char buffer[4096];
    for (int i = 0; i < 16; ++i) {
        const int n = g.port.read(buffer, static_cast<int>(sizeof(buffer)));
        if (n <= 0)
            break;
        appendRx(buffer, static_cast<std::size_t>(n));
        g.rxCount += static_cast<unsigned long>(n);
    }

    static double lastSignalPoll = 0.0;
    const double now = ImGui::GetTime();
    if (now - lastSignalPoll > 0.3) {
        lastSignalPoll = now;
        const serialtool::SerialPort::Signals signals = g.port.signals();
        g.cts = signals.cts;
        g.dsr = signals.dsr;
        g.dcd = signals.dcd;
    }
}

// ---------------------------------------------------------------------------
// Widget helpers
// ---------------------------------------------------------------------------

bool numericCombo(const char *label, int *value, const std::vector<int> &items)
{
    ImGui::TextUnformatted(label);
    ImGui::SameLine();

    char preview[32];
    std::snprintf(preview, sizeof(preview), "%d", *value);

    bool changed = false;
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::BeginCombo(label, preview)) {
        for (int item : items) {
            char text[32];
            std::snprintf(text, sizeof(text), "%d", item);
            const bool selected = (item == *value);
            if (ImGui::Selectable(text, selected)) {
                *value = item;
                changed = true;
            }
            if (selected)
                ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    return changed;
}

bool enumCombo(const char *label, int *value, const std::vector<int> &values,
               const char *const *names)
{
    ImGui::TextUnformatted(label);
    ImGui::SameLine();

    int index = 0;
    for (std::size_t i = 0; i < values.size(); ++i) {
        if (values[i] == *value) {
            index = static_cast<int>(i);
            break;
        }
    }

    bool changed = false;
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::BeginCombo(label, names[index])) {
        for (std::size_t i = 0; i < values.size(); ++i) {
            const bool selected = (values[i] == *value);
            if (ImGui::Selectable(names[i], selected)) {
                *value = values[i];
                changed = true;
            }
            if (selected)
                ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    return changed;
}

// ---------------------------------------------------------------------------
// Panels
// ---------------------------------------------------------------------------

void drawReceiveArea(float width, float height)
{
    // Keep a stable null-terminated copy for the read-only InputText. While the
    // widget is active (user selecting text) we must not resize the buffer,
    // because ImGui points directly at it in read-only mode.
    if (!g.rxWidgetActive) {
        const std::size_t length = g.rxDisplay.size();
        if (g.rxBuffer.capacity() < length + 1)
            g.rxBuffer.reserve(length + 1);
        g.rxBuffer.resize(length + 1);
        if (length > 0)
            std::memcpy(g.rxBuffer.data(), g.rxDisplay.data(), length);
        g.rxBuffer[length] = '\0';
    }

    const bool newData = (g.rxRevision != g.rxSeenRevision);
    if (newData)
        g.rxSeenRevision = g.rxRevision;

    // Follow the tail unless the user is selecting/scrolling the text.
    if (newData && !g.rxWidgetActive && !g.rxWidgetHovered)
        ImGui::SetNextWindowScroll(ImVec2(0.0f, 1.0e18f));

    ImGui::InputTextMultiline(
        "##receive", g.rxBuffer.data(), g.rxBuffer.size(),
        ImVec2(width, height),
        ImGuiInputTextFlags_ReadOnly | ImGuiInputTextFlags_WordWrap);
    g.rxWidgetActive = ImGui::IsItemActive();
    g.rxWidgetHovered = ImGui::IsItemHovered();

    if (g.rxDisplay.empty()) {
        const ImGuiStyle &style = ImGui::GetStyle();
        const ImVec2 origin = ImGui::GetItemRectMin();
        const ImVec2 pos(origin.x + style.FramePadding.x + 4.0f,
                         origin.y + style.FramePadding.y + 2.0f);
        ImGui::GetWindowDrawList()->AddText(
            pos, ImGui::GetColorU32(ImGuiCol_TextDisabled), "等待串口数据 ...");
    }
}

void drawMultiStringsTab()
{
    const ImGuiTableFlags flags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg
                                  | ImGuiTableFlags_SizingStretchProp;
    if (ImGui::BeginTable("##multi", 3, flags)) {
        ImGui::TableSetupColumn("HEX", ImGuiTableColumnFlags_WidthFixed, 46.0f);
        ImGui::TableSetupColumn("字符串", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("发送", ImGuiTableColumnFlags_WidthFixed, 64.0f);
        ImGui::TableHeadersRow();

        for (std::size_t i = 0; i < g.multi.size(); ++i) {
            MultiEntry &entry = g.multi[i];
            // Use a string prefix so row ID seeds never collide with the
            // column IDs pushed by TableHeadersRow().
            ImGui::PushID("row");
            ImGui::PushID(static_cast<int>(i));
            ImGui::TableNextRow();

            ImGui::TableSetColumnIndex(0);
            ImGui::Checkbox("##hex", &entry.hex);

            ImGui::TableSetColumnIndex(1);
            ImGui::SetNextItemWidth(-1.0f);
            ImGui::InputText("##text", entry.text, sizeof(entry.text));

            ImGui::TableSetColumnIndex(2);
            if (ImGui::Button("发送", ImVec2(-1.0f, 0.0f)))
                sendMultiEntry(entry);
            ImGui::PopID();
            ImGui::PopID();
        }
        ImGui::EndTable();
    }

    if (ImGui::Button("添加")) {
        MultiEntry entry;
        entry.hex = true;
        entry.text[0] = '\0';
        g.multi.push_back(entry);
    }
    ImGui::SameLine();
    if (ImGui::Button("删除末行") && !g.multi.empty())
        g.multi.pop_back();
    ImGui::SameLine();
    if (ImGui::Button("清空"))
        g.multi.clear();
}

void drawInfoTab()
{
    ImGui::Text("当前串口: %s",
                g.port.isOpen() ? g.port.name().c_str() : "(未打开)");
    ImGui::Text("参数: %d %d%c%d",
                g.config.baudrate, g.config.bits,
                g.config.parity == 0 ? 'N'
                                     : (g.config.parity == 1 ? 'O' : 'E'),
                g.config.stopbits);
    ImGui::Separator();
    ImGui::Text("检测到的串口 (%d):", static_cast<int>(g.ports.size()));
    for (const std::string &name : g.ports)
        ImGui::BulletText("%s", name.c_str());
    ImGui::Separator();
    ImGui::TextWrapped(
        "提示: 打开串口后即可收发数据。HEX 显示用于查看原始字节，"
        "HEX 发送会按十六进制解析输入框内容。");
}

void drawSidePanel(float width, float height)
{
    ImGui::BeginChild("##side", ImVec2(width, height), ImGuiChildFlags_Borders,
                      0);
    if (ImGui::BeginTabBar("##sideTabs")) {
        if (ImGui::BeginTabItem("多条字符串定义")) {
            drawMultiStringsTab();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("串口资料")) {
            drawInfoTab();
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    ImGui::EndChild();
}

void drawFileRow(float filenameWidth)
{
    if (ImGui::Button("打开文件")) {
        g.fileDialogDirty = true;
        ImGui::OpenPopup("打开文件");
    }
    ImGui::SameLine();
    ImGui::TextUnformatted("文件名");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(filenameWidth);
    ImGui::InputText("##filename", g.filename, sizeof(g.filename));
    ImGui::SameLine();
    if (ImGui::Button("发送文件"))
        sendFile();
    ImGui::SameLine();
    if (ImGui::Button("保存窗口"))
        saveWindow();
    ImGui::SameLine();
    if (ImGui::Button("清除窗口")) {
        g.rxRaw.clear();
        g.rxDisplay.clear();
        g.displayBytes = 0;
        ++g.rxRevision;
        setStatus("窗口已清除");
    }
    ImGui::SameLine();
    if (ImGui::Checkbox("HEX显示", &g.hexDisplay))
        rebuildRxDisplay();
    ImGui::SameLine();
    if (ImGui::Checkbox("自动循环发送", &g.autoSend))
        g.lastAutoSend = ImGui::GetTime();
    ImGui::SameLine();
    ImGui::TextUnformatted("间隔");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(70.0f);
    ImGui::InputInt("##interval", &g.autoIntervalMs, 0, 0);
    if (g.autoIntervalMs < 10)
        g.autoIntervalMs = 10;
    ImGui::SameLine();
    ImGui::TextUnformatted("ms");
}

void drawPortRow()
{
    ImGui::TextUnformatted("串口号");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(190.0f);
    if (ImGui::BeginCombo("##port", currentPortName())) {
        for (std::size_t i = 0; i < g.ports.size(); ++i) {
            const bool selected = (static_cast<int>(i) == g.portIndex);
            if (ImGui::Selectable(g.ports[i].c_str(), selected))
                g.portIndex = static_cast<int>(i);
            if (selected)
                ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    if (ImGui::Button("刷新"))
        refreshPorts();
    ImGui::SameLine();
    ImGui::TextColored(g.port.isOpen() ? ImVec4(0.1f, 0.7f, 0.2f, 1.0f)
                                       : ImVec4(0.8f, 0.2f, 0.2f, 1.0f),
                       "●");
    ImGui::SameLine();
    if (ImGui::Button(g.port.isOpen() ? "关闭串口" : "打开串口"))
        togglePort();
    ImGui::SameLine();
    if (ImGui::Button("关于"))
        ImGui::OpenPopup("关于");
    ImGui::SameLine();
    if (ImGui::Button(g.showSide ? "隐藏" : "显示"))
        g.showSide = !g.showSide;
}

void drawAboutPopup()
{
    if (!ImGui::BeginPopupModal("关于", nullptr,
                                ImGuiWindowFlags_AlwaysAutoResize))
        return;

    ImGui::TextUnformatted("串口调试助手");
    ImGui::Separator();
    ImGui::TextUnformatted("界面参考 SSCOM3.2（作者：聂小猛(丁丁)）");
    ImGui::TextUnformatted("http://mcu51.com");
    ImGui::Spacing();
    ImGui::TextUnformatted("本程序基于以下开源项目：");
    ImGui::BulletText("Dear ImGui - MIT License");
    ImGui::BulletText("libserialport - LGPL-3.0-or-later");
    ImGui::BulletText("SDL2 - zlib License（桌面后端）");
    ImGui::Spacing();
    if (ImGui::Button("确定", ImVec2(120.0f, 0.0f)))
        ImGui::CloseCurrentPopup();

    ImGui::EndPopup();
}

void drawBottomPanel()
{
    const float width = ImGui::GetContentRegionAvail().x;
    const float columnA = width * 0.20f;
    const float columnB = width * 0.22f;

    // Serial settings.
    ImGui::BeginChild("##settings", ImVec2(columnA, 0), 0, 0);
    bool configChanged = false;
    configChanged |= numericCombo("波特率", &g.config.baudrate,
                                  {1200, 2400, 4800, 9600, 14400, 19200, 38400,
                                   57600, 115200, 230400, 460800, 921600});
    configChanged |= numericCombo("数据位", &g.config.bits, {5, 6, 7, 8});
    configChanged |= numericCombo("停止位", &g.config.stopbits, {1, 2});
    static const char *const parityNames[] = {"None", "Odd", "Even", "Mark",
                                              "Space"};
    configChanged |= enumCombo("校验位", &g.config.parity, {0, 1, 2, 3, 4},
                               parityNames);
    static const char *const flowNames[] = {"None", "XON/XOFF", "RTS/CTS",
                                            "DTR/DSR"};
    configChanged |= enumCombo("流控制", &g.config.flowcontrol, {0, 1, 2, 3},
                               flowNames);
    if (configChanged)
        applyConfigIfOpen();
    ImGui::EndChild();

    ImGui::SameLine();

    // Flags and auto send.
    ImGui::BeginChild("##flags", ImVec2(columnB, 0), 0, 0);
    if (ImGui::Checkbox("DTR", &g.dtr) && g.port.isOpen())
        g.port.setDtr(g.dtr);
    ImGui::SameLine();
    if (ImGui::Checkbox("RTS", &g.rts) && g.port.isOpen())
        g.port.setRts(g.rts);
    if (ImGui::Checkbox("定时发送", &g.autoSend))
        g.lastAutoSend = ImGui::GetTime();
    ImGui::SameLine();
    ImGui::SetNextItemWidth(70.0f);
    ImGui::InputInt("##interval2", &g.autoIntervalMs, 0, 0);
    if (g.autoIntervalMs < 10)
        g.autoIntervalMs = 10;
    ImGui::SameLine();
    ImGui::TextUnformatted("ms/次");
    ImGui::Checkbox("HEX发送", &g.hexSend);
    ImGui::SameLine();
    ImGui::Checkbox("发送新行", &g.sendNewline);
    ImGui::EndChild();

    ImGui::SameLine();

    // Send box and log.
    ImGui::BeginChild("##send", ImVec2(0, 0), 0, 0);
    ImGui::TextUnformatted("字符串输入框");
    ImGui::InputTextMultiline("##sendtext", g.sendText, sizeof(g.sendText),
                              ImVec2(-1.0f, ImGui::GetFontSize() * 3.2f));
    if (ImGui::Button("发送", ImVec2(90.0f, 0.0f)))
        sendCurrentText();
    ImGui::SameLine();
    if (ImGui::Button("清空输入"))
        g.sendText[0] = '\0';
    ImGui::SameLine();
    ImGui::TextDisabled("%s", g.status.c_str());

    ImGui::BeginChild("##log", ImVec2(-1.0f, 0.0f), ImGuiChildFlags_Borders, 0);
    const bool wasAtBottom =
        ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 1.0f;
    ImGui::TextUnformatted(g.log.c_str(), g.log.c_str() + g.log.size());
    if (wasAtBottom)
        ImGui::SetScrollHereY(1.0f);
    ImGui::EndChild();
    ImGui::EndChild();
}

void drawStatusBar()
{
    char text[512];
    std::snprintf(text, sizeof(text),
                  "状态: %s    S:%lu  R:%lu    %s %s    %d bps    "
                  "CTS=%d DSR=%d RLSD=%d",
                  g.status.c_str(), g.txCount, g.rxCount,
                  currentPortName()[0] ? currentPortName() : "无串口",
                  g.port.isOpen() ? "已打开" : "已关闭", g.config.baudrate,
                  g.cts ? 1 : 0, g.dsr ? 1 : 0, g.dcd ? 1 : 0);
    ImGui::Separator();
    ImGui::TextUnformatted(text);
}

} // namespace

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

void ConfigureUi()
{
    ImGui::StyleColorsLight();
    ImGuiStyle &style = ImGui::GetStyle();
    style.WindowRounding = 0.0f;
    style.ChildRounding = 0.0f;
    style.FrameRounding = 2.0f;
    style.GrabRounding = 2.0f;
    style.ScrollbarRounding = 2.0f;
    style.WindowBorderSize = 0.0f;
    style.FrameBorderSize = 1.0f;

    style.Colors[ImGuiCol_WindowBg] = ImVec4(0.93f, 0.93f, 0.95f, 1.0f);
    style.Colors[ImGuiCol_ChildBg] = ImVec4(1.00f, 1.00f, 1.00f, 1.0f);
    style.Colors[ImGuiCol_FrameBg] = ImVec4(1.00f, 1.00f, 1.00f, 1.0f);
    style.Colors[ImGuiCol_Border] = ImVec4(0.62f, 0.62f, 0.66f, 1.0f);
    style.Colors[ImGuiCol_Text] = ImVec4(0.08f, 0.08f, 0.10f, 1.0f);

    loadFont();
    initializeState();
}

void DrawUi()
{
    pollSerial();
    if (g.portsDirty)
        refreshPorts();

    // Auto repeat send.
    if (g.autoSend && g.port.isOpen()) {
        const double now = ImGui::GetTime();
        if (now - g.lastAutoSend >= g.autoIntervalMs / 1000.0) {
            g.lastAutoSend = now;
            if (g.sendText[0] != '\0')
                sendCurrentText();
        }
    }

    const ImGuiViewport *viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->WorkPos);
    ImGui::SetNextWindowSize(viewport->WorkSize);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6.0f, 6.0f));

    const ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize
        | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse
        | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollbar
        | ImGuiWindowFlags_NoScrollWithMouse;

    ImGui::Begin("串口调试助手", nullptr, flags);

    const ImGuiStyle &style = ImGui::GetStyle();
    const float em = ImGui::GetFontSize();
    const float rowHeight = ImGui::GetFrameHeightWithSpacing();
    const float availWidth = ImGui::GetContentRegionAvail().x;
    const float availHeight = ImGui::GetContentRegionAvail().y;

    const float statusHeight = ImGui::GetTextLineHeight() + style.ItemSpacing.y;
    const float bottomHeight = em * 10.0f;
    const float rowsHeight = rowHeight * 2.0f;
    float topHeight = availHeight - bottomHeight - rowsHeight - statusHeight
                      - style.ItemSpacing.y * 3.0f;
    if (topHeight < em * 6.0f)
        topHeight = em * 6.0f;

    const float sideWidth = em * 19.0f;
    float receiveWidth = availWidth;
    if (g.showSide)
        receiveWidth = availWidth - sideWidth - style.ItemSpacing.x;

    drawReceiveArea(receiveWidth, topHeight);
    if (g.showSide) {
        ImGui::SameLine();
        drawSidePanel(sideWidth, topHeight);
    }

    const float filenameWidth = em * 12.0f;
    drawFileRow(filenameWidth);
    drawPortRow();

    ImGui::BeginChild("##bottom", ImVec2(0.0f, bottomHeight),
                      ImGuiChildFlags_Borders, 0);
    drawBottomPanel();
    ImGui::EndChild();

    drawStatusBar();
    drawAboutPopup();
    drawFileDialog();

    ImGui::End();
    ImGui::PopStyleVar();
}

} // namespace imgui_demo
