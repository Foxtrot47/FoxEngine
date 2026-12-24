#include "EditorTheme.h"
#include "EditorIcons.h"
#include "Engine/Core/ProjectRoot.h"
#include <imgui.h>
#include <cstdint>
#include <filesystem>
#include <string>

namespace Editor {
namespace {
ImVec4 Hex(uint32_t rgb, float alpha = 1.0f)
{
    return ImVec4(((rgb >> 16) & 255) / 255.0f, ((rgb >> 8) & 255) / 255.0f,
                 (rgb & 255) / 255.0f, alpha);
}

void ApplyColors(ImGuiStyle& style)
{
    // UE5 Slate-like: near-black recessed areas, grey panels, blue accent for
    // focus/active state. Orange is reserved for the viewport selection.
    ImGui::StyleColorsDark(&style);
    auto* c = style.Colors;
    c[ImGuiCol_Text] = Hex(0xD0D0D0);
    c[ImGuiCol_TextDisabled] = Hex(0x7A7A7A);
    c[ImGuiCol_WindowBg] = Hex(0x1F1F1F);
    c[ImGuiCol_ChildBg] = Hex(0x1A1A1A);
    c[ImGuiCol_PopupBg] = Hex(0x242424, 0.98f);
    c[ImGuiCol_Border] = Hex(0x0B0B0B);
    c[ImGuiCol_BorderShadow] = Hex(0x000000, 0.0f);
    c[ImGuiCol_FrameBg] = Hex(0x161618);
    c[ImGuiCol_FrameBgHovered] = Hex(0x2A2A2E);
    c[ImGuiCol_FrameBgActive] = Hex(0x333338);
    c[ImGuiCol_TitleBg] = Hex(0x111111);
    c[ImGuiCol_TitleBgActive] = Hex(0x161616);
    c[ImGuiCol_TitleBgCollapsed] = Hex(0x111111);
    c[ImGuiCol_MenuBarBg] = Hex(0x151515);
    c[ImGuiCol_ScrollbarBg] = Hex(0x151515);
    c[ImGuiCol_ScrollbarGrab] = Hex(0x3D3D3D);
    c[ImGuiCol_ScrollbarGrabHovered] = Hex(0x575757);
    c[ImGuiCol_ScrollbarGrabActive] = Hex(0x6E6E6E);
    c[ImGuiCol_Button] = Hex(0x343434);
    c[ImGuiCol_ButtonHovered] = Hex(0x484848);
    c[ImGuiCol_ButtonActive] = Hex(0x0E4F9C);
    c[ImGuiCol_Header] = Hex(0x2E2E2E);
    c[ImGuiCol_HeaderHovered] = Hex(0x3A3A3A);
    c[ImGuiCol_HeaderActive] = Hex(0x0E5CB8);
    c[ImGuiCol_CheckMark] = Hex(0x2B8FFF);
    c[ImGuiCol_SliderGrab] = Hex(0x1A74D8);
    c[ImGuiCol_SliderGrabActive] = Hex(0x3C98FF);
    c[ImGuiCol_Separator] = Hex(0x0B0B0B);
    c[ImGuiCol_SeparatorHovered] = Hex(0x1A74D8);
    c[ImGuiCol_SeparatorActive] = Hex(0x3C98FF);
    c[ImGuiCol_ResizeGrip] = Hex(0x484848, 0.35f);
    c[ImGuiCol_ResizeGripHovered] = Hex(0x1A74D8);
    c[ImGuiCol_ResizeGripActive] = Hex(0x3C98FF);
    c[ImGuiCol_InputTextCursor] = Hex(0xE0E0E0);
    c[ImGuiCol_Tab] = Hex(0x141414);
    c[ImGuiCol_TabHovered] = Hex(0x343434);
    c[ImGuiCol_TabSelected] = Hex(0x242424);
    c[ImGuiCol_TabSelectedOverline] = Hex(0x2B8FFF);
    c[ImGuiCol_TabDimmed] = Hex(0x111111);
    c[ImGuiCol_TabDimmedSelected] = Hex(0x1F1F1F);
    c[ImGuiCol_TabDimmedSelectedOverline] = Hex(0x4A4A4A);
    c[ImGuiCol_DockingPreview] = Hex(0x1A74D8, 0.5f);
    c[ImGuiCol_DockingEmptyBg] = Hex(0x0B0B0B);
    c[ImGuiCol_PlotHistogram] = Hex(0x1A74D8);
    c[ImGuiCol_PlotHistogramHovered] = Hex(0x3C98FF);
    c[ImGuiCol_TableHeaderBg] = Hex(0x262626);
    c[ImGuiCol_TableBorderStrong] = Hex(0x0B0B0B);
    c[ImGuiCol_TableBorderLight] = Hex(0x2A2A2A);
    c[ImGuiCol_TableRowBg] = Hex(0xFFFFFF, 0.0f);
    c[ImGuiCol_TableRowBgAlt] = Hex(0xFFFFFF, 0.022f);
    c[ImGuiCol_TextSelectedBg] = Hex(0x1A74D8, 0.55f);
    c[ImGuiCol_DragDropTarget] = Hex(0x3C98FF);
    c[ImGuiCol_NavCursor] = Hex(0x3C98FF);
    c[ImGuiCol_ModalWindowDimBg] = Hex(0x000000, 0.6f);
}

void ApplyGeometry(ImGuiStyle& style)
{
    style.WindowRounding = 3;
    style.ChildRounding = 2;
    style.FrameRounding = 3;
    style.PopupRounding = 4;
    style.ScrollbarRounding = 4;
    style.GrabRounding = 3;
    style.TabRounding = 4;
    style.WindowBorderSize = 1;
    style.ChildBorderSize = 1;
    style.PopupBorderSize = 1;
    style.FrameBorderSize = 0;
    style.TabBorderSize = 0;
    style.TabBarOverlineSize = 2;
    style.WindowPadding = { 8, 8 };
    style.FramePadding = { 8, 4 };
    style.CellPadding = { 6, 3 };
    style.ItemSpacing = { 7, 5 };
    style.ItemInnerSpacing = { 6, 4 };
    style.IndentSpacing = 16;
    style.ScrollbarSize = 12;
    style.GrabMinSize = 10;
    style.WindowTitleAlign = { 0, 0.5f };
    style.SeparatorTextBorderSize = 1;
    style.SeparatorTextPadding = { 12, 4 };
    style.DockingSeparatorSize = 3;
}

ImFont* s_largeIcons = nullptr;
void LoadFonts()
{
    ImGuiIO& io = ImGui::GetIO();
    for (const char* font : { "C:/Windows/Fonts/segoeui.ttf", "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
                              "/usr/share/fonts/noto/NotoSans-Regular.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
                              "/usr/share/fonts/TTF/DejaVuSans.ttf" })
    {
        std::error_code ec;
        if (std::filesystem::exists(font, ec))
        {
            io.Fonts->AddFontFromFileTTF(font, 16.0f);
            break;
        }
    }
    if (io.Fonts->Fonts.empty()) io.Fonts->AddFontDefault();
    const std::string icons = SE::EnginePath("ThirdParty/fonts/MaterialIcons-Regular.ttf").string();
    if (!std::filesystem::exists(icons)) return;
    static const ImWchar ranges[] = { k_iconRangeMin, k_iconRangeMax, 0 };
    ImFontConfig cfg;
    cfg.MergeMode = true;
    cfg.PixelSnapH = true;
    cfg.GlyphMinAdvanceX = 16.0f;
    cfg.GlyphOffset = { 0, 3 };
    io.Fonts->AddFontFromFileTTF(icons.c_str(), 16.0f, &cfg, ranges);
    ImFontConfig big;
    big.PixelSnapH = true;
    s_largeIcons = io.Fonts->AddFontFromFileTTF(icons.c_str(), 44.0f, &big, ranges);
}
}
ImFont* LargeIconFont() { return s_largeIcons; }
void ApplyTheme()
{
    ImGuiStyle& style = ImGui::GetStyle();
    ApplyColors(style);
    ApplyGeometry(style);
    LoadFonts();
}
} // namespace Editor
