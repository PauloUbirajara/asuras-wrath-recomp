#include "launcher_theme.h"

namespace asura::ui {

namespace {

// Dark brown with light text, as Android's (colors.xml panel, field...).
class DarkTheme final : public LauncherTheme {
 public:
  const char* Id() const override { return "dark"; }
  const char* Name() const override { return "Dark"; }
  bool Parchment() const override { return false; }
  const LauncherPalette& Palette() const override {
    static const LauncherPalette palette{
        .panel = ImVec4(0.165f, 0.137f, 0.118f, 1.0f),
        .panel_band = ImVec4(0.125f, 0.106f, 0.090f, 1.0f),
        .panel_text = ImVec4(0.92f, 0.886f, 0.827f, 1.0f),
        .panel_text_dim = ImVec4(0.71f, 0.66f, 0.585f, 1.0f),
        .field = ImVec4(0.25f, 0.21f, 0.176f, 1.0f),
        .field_hover = ImVec4(0.32f, 0.275f, 0.23f, 1.0f),
        .popup = ImVec4(0.20f, 0.17f, 0.145f, 0.98f),
        // Lighter than the accent, to read on the dark panel.
        .restart_mark = ImVec4(1.0f, 0.54f, 0.44f, 1.0f),
        .link = ImVec4(0.85f, 0.40f, 0.24f, 1.0f),
        .unlocked_row = ImVec4(1.0f, 0.97f, 0.88f, 0.10f),
        .good = ImVec4(0.55f, 0.80f, 0.49f, 1.0f),
        .pad_dim = IM_COL32(255, 255, 255, 30),
        .background = ImVec4(0.118f, 0.118f, 0.122f, 1.0f),
        .sidebar = ImVec4(0.098f, 0.098f, 0.106f, 1.0f),
        .side_text = ImVec4(0.92f, 0.90f, 0.86f, 1.0f),
        .side_text_dim = ImVec4(0.62f, 0.60f, 0.58f, 1.0f),
        .side_notice = ImVec4(0.95f, 0.55f, 0.40f, 1.0f),
        .side_button = ImVec4(0.20f, 0.20f, 0.21f, 1.0f),
        .side_button_hover = ImVec4(0.28f, 0.28f, 0.30f, 1.0f),
        .side_button_selected = ImVec4(0.36f, 0.30f, 0.24f, 1.0f),
        .side_border = ImVec4(0.32f, 0.32f, 0.34f, 1.0f),
        .light_side = false,
    };
    return palette;
  }
};

// The first look: dark ink on the parchment image, beige fields.
class ParchmentTheme final : public LauncherTheme {
 public:
  const char* Id() const override { return "parchment"; }
  const char* Name() const override { return "Parchment"; }
  bool Parchment() const override { return true; }
  const LauncherPalette& Palette() const override {
    static const LauncherPalette palette{
        .panel = ImVec4(0.60f, 0.56f, 0.50f, 1.0f),
        .panel_band = ImVec4(0.47f, 0.42f, 0.36f, 1.0f),
        .panel_text = ImVec4(0.13f, 0.10f, 0.08f, 1.0f),
        .panel_text_dim = ImVec4(0.27f, 0.23f, 0.19f, 1.0f),
        .field = ImVec4(0.76f, 0.72f, 0.65f, 1.0f),
        .field_hover = ImVec4(0.82f, 0.78f, 0.71f, 1.0f),
        .popup = ImVec4(0.76f, 0.72f, 0.65f, 1.0f),
        // Darker than the accent (meant for the dark sidebar).
        .restart_mark = ImVec4(0.62f, 0.16f, 0.06f, 1.0f),
        .link = ImVec4(0.55f, 0.12f, 0.04f, 1.0f),
        .unlocked_row = ImVec4(1.0f, 0.97f, 0.88f, 0.22f),
        .good = ImVec4(0.16f, 0.42f, 0.12f, 1.0f),
        .pad_dim = IM_COL32(0, 0, 0, 40),
        .background = ImVec4(0.118f, 0.118f, 0.122f, 1.0f),
        .sidebar = ImVec4(0.098f, 0.098f, 0.106f, 1.0f),
        .side_text = ImVec4(0.92f, 0.90f, 0.86f, 1.0f),
        .side_text_dim = ImVec4(0.62f, 0.60f, 0.58f, 1.0f),
        .side_notice = ImVec4(0.95f, 0.55f, 0.40f, 1.0f),
        .side_button = ImVec4(0.20f, 0.20f, 0.21f, 1.0f),
        .side_button_hover = ImVec4(0.28f, 0.28f, 0.30f, 1.0f),
        .side_button_selected = ImVec4(0.36f, 0.30f, 0.24f, 1.0f),
        .side_border = ImVec4(0.32f, 0.32f, 0.34f, 1.0f),
        .light_side = false,
    };
    return palette;
  }
};

// Warm white pages and menu side, dark text, as Android's Light.
class LightTheme final : public LauncherTheme {
 public:
  const char* Id() const override { return "light"; }
  const char* Name() const override { return "Light"; }
  bool Parchment() const override { return false; }
  const LauncherPalette& Palette() const override {
    static const LauncherPalette palette{
        .panel = ImVec4(0.980f, 0.969f, 0.949f, 1.0f),
        // Darker than the fields: the key slots and slider grabs on them.
        .panel_band = ImVec4(0.85f, 0.81f, 0.75f, 1.0f),
        .panel_text = ImVec4(0.129f, 0.102f, 0.078f, 1.0f),
        .panel_text_dim = ImVec4(0.37f, 0.32f, 0.275f, 1.0f),
        .field = ImVec4(0.925f, 0.898f, 0.855f, 1.0f),
        .field_hover = ImVec4(0.867f, 0.827f, 0.773f, 1.0f),
        .popup = ImVec4(0.96f, 0.945f, 0.92f, 0.98f),
        .restart_mark = ImVec4(0.72f, 0.27f, 0.12f, 1.0f),
        .link = ImVec4(0.66f, 0.22f, 0.08f, 1.0f),
        .unlocked_row = ImVec4(0.80f, 0.33f, 0.18f, 0.12f),
        .good = ImVec4(0.18f, 0.43f, 0.16f, 1.0f),
        .pad_dim = IM_COL32(0, 0, 0, 34),
        .background = ImVec4(0.937f, 0.922f, 0.894f, 1.0f),
        .sidebar = ImVec4(0.902f, 0.878f, 0.839f, 1.0f),
        .side_text = ImVec4(0.165f, 0.137f, 0.118f, 1.0f),
        .side_text_dim = ImVec4(0.43f, 0.385f, 0.337f, 1.0f),
        .side_notice = ImVec4(0.72f, 0.27f, 0.12f, 1.0f),
        .side_button = ImVec4(0.945f, 0.925f, 0.894f, 1.0f),
        .side_button_hover = ImVec4(0.992f, 0.984f, 0.969f, 1.0f),
        .side_button_selected = ImVec4(0.96f, 0.84f, 0.74f, 1.0f),
        .side_border = ImVec4(0.74f, 0.70f, 0.64f, 1.0f),
        .light_side = true,
    };
    return palette;
  }
};

const DarkTheme kDark;
const ParchmentTheme kParchmentTheme;
const LightTheme kLight;
const LauncherTheme* const kThemes[] = {&kDark, &kLight, &kParchmentTheme};

}  // namespace

const LauncherTheme& LauncherThemeFor(std::string_view id) {
  for (const LauncherTheme* theme : kThemes) {
    if (id == theme->Id()) return *theme;
  }
  return kParchmentTheme;  // the default
}

std::span<const LauncherTheme* const> LauncherThemes() { return kThemes; }

}  // namespace asura::ui
