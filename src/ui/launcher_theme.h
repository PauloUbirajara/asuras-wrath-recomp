#pragma once
// How the launcher looks before the game (Settings > System > Theme): the
// page's colours and whether the parchment image is behind it. One
// implementation per theme; LauncherThemeFor picks it by its config name
// (launcher.cfg theme=). Over the running game the launcher keeps its own
// see-through colours whatever the theme.

#include <span>
#include <string_view>

#include <imgui.h>

namespace asura::ui {

struct LauncherPalette {
  ImVec4 panel, panel_band, panel_text, panel_text_dim, field, field_hover, popup;
  ImVec4 restart_mark, link, unlocked_row;
  // Found / ready / added (Game data's statuses), as Android's good.
  ImVec4 good;
  // The controller test's empty parts (stick and trigger wells) on the page.
  ImU32 pad_dim;
  // The menu's side (the logo, the pages, Play): its background and the
  // window's around it, text, the page buttons (no band texture when
  // light_side), and the logo drawn dark on a light side.
  ImVec4 background, sidebar, side_text, side_text_dim, side_notice;
  ImVec4 side_button, side_button_hover, side_button_selected, side_border;
  bool light_side;
};

class LauncherTheme {
 public:
  virtual ~LauncherTheme() = default;
  // launcher.cfg theme= ("dark", "parchment", "light"), as Android's.
  virtual const char* Id() const = 0;
  // Its name in Settings (English: T() translates it).
  virtual const char* Name() const = 0;
  virtual const LauncherPalette& Palette() const = 0;
  // The parchment image (assets/ui) behind the pages, else the plain panel.
  virtual bool Parchment() const = 0;
};

// The theme with that config name; the default (dark) when unknown.
const LauncherTheme& LauncherThemeFor(std::string_view id);
// Every theme, in Settings' order.
std::span<const LauncherTheme* const> LauncherThemes();

}  // namespace asura::ui
