#pragma once

namespace imgui_demo {

// Applies the application style and loads a CJK-capable font. Must be called
// once after ImGui::CreateContext() and before the first ImGui::NewFrame().
void ConfigureUi();

// Builds the UI for the current frame (must be called between NewFrame and Render).
void DrawUi();

} // namespace imgui_demo
