#include "translation.h"

#include <cstdlib>
#include <fstream>
#include <map>
#include <string>
#include <vector>
#include <mutex>

#include "../platform/platform.h"

namespace asura::ui {

namespace fs = std::filesystem;

namespace {
std::string RussianText(const std::string& text);

// A fan translation: its launcher.cfg language, the game language whose files
// it replaces, its folder under assets/translations, its credit, and how its
// text reads as Unicode. One implementation per translation that differs.
class Translation {
 public:
  constexpr Translation(uint32_t language, uint32_t game_language, const char* tag,
                        const char* credit)
      : language_(language), game_language_(game_language), tag_(tag), credit_(credit) {}
  virtual ~Translation() = default;
  uint32_t Language() const { return language_; }
  uint32_t GameLanguage() const { return game_language_; }
  const char* Tag() const { return tag_; }
  const char* Credit() const { return credit_; }
  // Its text (a save's titles...) as Unicode: as it is, but for one drawn
  // with redrawn glyphs.
  virtual std::string Text(const std::string& text) const { return text; }

 private:
  uint32_t language_, game_language_;
  const char* tag_;
  const char* credit_;
};

// Cyrillic drawn with redrawn Latin-1 glyphs (RussianText).
class RussianTranslation final : public Translation {
 public:
  using Translation::Translation;
  std::string Text(const std::string& text) const override { return RussianText(text); }
};

const Translation* Find(uint32_t language) {
  static const Translation portuguese(
      kLanguagePortugueseBrazil, 5, "pt-BR",  // over Spanish
      "Fan translation by XEX Brasil and Brazilian Warriors (joao13traducoes.com).");
  static const RussianTranslation russian(kLanguageRussian, 1, "ru",  // over English
                                          "Fan translation by void2012 (of the PS3 release).");
  static const Translation portuguese_hand(kLanguagePortugueseBrazilHand, 5,
                                           "pt-BR-hand",  // over Spanish
                                           "The project's own translation, based on the English text.");
  for (const Translation* t : {&portuguese, static_cast<const Translation*>(&russian), &portuguese_hand}) {
    if (t->Language() == language) return t;
  }
  return nullptr;
}
}  // namespace

bool IsTranslation(uint32_t language) { return Find(language) != nullptr; }

uint32_t GameLanguage(uint32_t language) {
  const Translation* t = Find(language);
  return t ? t->GameLanguage() : language;
}

const char* TranslationCredit(uint32_t language) {
  const Translation* t = Find(language);
  return t ? t->Credit() : "";
}

fs::path TranslationDir(uint32_t language) {
  const Translation* t = Find(language);
  if (!t) return {};
  // Debug: another copy of the translation's folder (tests of its files).
  if (const char* dir = std::getenv("ASURA_TRANSLATION_DIR"); dir && *dir) return fs::path(dir);
  const fs::path exe = asura::platform::ExePath();
  if (exe.empty()) return {};
  const fs::path dir = exe.parent_path() / "assets" / "translations" / t->Tag();
  std::error_code ec;
  return fs::is_directory(dir / "BCGame", ec) ? dir : fs::path();
}

fs::path GameFileFor(const fs::path& game_root, uint32_t language, const fs::path& relative) {
  const fs::path dir = TranslationDir(language);
  std::error_code ec;
  if (!dir.empty() && fs::is_regular_file(dir / relative, ec)) return dir / relative;
  return game_root / relative;
}

TranslatedAchievement TranslatedAchievementText(uint32_t language, uint32_t id) {
  static std::mutex mutex;
  static std::map<uint32_t, std::map<uint32_t, TranslatedAchievement>> lists;
  std::lock_guard lock(mutex);
  auto it = lists.find(language);
  if (it == lists.end()) {
    std::map<uint32_t, TranslatedAchievement> list;
    if (const fs::path dir = TranslationDir(language); !dir.empty()) {
      std::ifstream in(dir / "achievements.tsv");
      std::string line;
      std::getline(in, line);  // header
      while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const size_t a = line.find('\t');
        const size_t b = a == std::string::npos ? a : line.find('\t', a + 1);
        if (b == std::string::npos) continue;
        list[uint32_t(std::strtoul(line.c_str(), nullptr, 10))] = {line.substr(a + 1, b - a - 1),
                                                                    line.substr(b + 1)};
      }
    }
    it = lists.emplace(language, std::move(list)).first;
  }
  const auto found = it->second.find(id);
  return found == it->second.end() ? TranslatedAchievement{} : found->second;
}

namespace {

std::u32string Utf8ToCodepoints(const std::string& s) {
  std::u32string out;
  for (size_t i = 0; i < s.size();) {
    const unsigned char c = s[i];
    char32_t cp = c;
    int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
    if (extra) cp = c & (0x3F >> extra);
    ++i;
    for (; extra > 0 && i < s.size(); --extra, ++i) cp = (cp << 6) | (s[i] & 0x3F);
    out.push_back(cp);
  }
  return out;
}

void AppendUtf8(std::string& out, char32_t cp) {
  if (cp < 0x80) {
    out += char(cp);
  } else if (cp < 0x800) {
    out += char(0xC0 | (cp >> 6));
    out += char(0x80 | (cp & 0x3F));
  } else if (cp < 0x10000) {
    out += char(0xE0 | (cp >> 12));
    out += char(0x80 | ((cp >> 6) & 0x3F));
    out += char(0x80 | (cp & 0x3F));
  } else {
    out += char(0xF0 | (cp >> 18));
    out += char(0x80 | ((cp >> 12) & 0x3F));
    out += char(0x80 | ((cp >> 6) & 0x3F));
    out += char(0x80 | (cp & 0x3F));
  }
}

// The Russian patch's glyphs (tools/make_ru_pack.py CYRILLIC, reversed).
char32_t RussianLetter(char32_t c) {
  static const std::map<char32_t, char32_t> kMap = {
      {U'È', U'Б'}, {U'É', U'Г'}, {U'Ä', U'Д'}, {U'Æ', U'Ж'}, {U'Ü', U'И'}, {U'Û', U'Й'},
      {U'À', U'Л'}, {U'Á', U'П'}, {U'Ý', U'У'}, {U'Ô', U'Ф'}, {U'Ù', U'Ц'}, {U'Ú', U'Ч'},
      {U'Ã', U'Ш'}, {U'Å', U'Ы'}, {U'Ê', U'Ь'}, {U'Ë', U'Э'}, {U'Ó', U'Ю'}, {U'Â', U'Я'},
      {U'à', U'а'}, {U'á', U'б'}, {U'â', U'в'}, {U'ã', U'г'}, {U'ä', U'д'}, {U'æ', U'ж'},
      {U'ð', U'з'}, {U'è', U'и'}, {U'é', U'й'}, {U'ê', U'к'}, {U'ë', U'л'}, {U'Ð', U'м'},
      {U'ò', U'н'}, {U'ó', U'п'}, {U'ô', U'т'}, {U'Ç', U'ф'}, {U'ù', U'ц'}, {U'ú', U'ч'},
      {U'Õ', U'ш'}, {U'õ', U'ъ'}, {U'Ñ', U'ы'}, {U'å', U'ь'}, {U'ç', U'э'}, {U'Ö', U'ю'},
      {U'ö', U'я'},
  };
  const auto it = kMap.find(c);
  return it == kMap.end() ? 0 : it->second;
}

// Latin letters drawn as their Cyrillic lookalikes.
char32_t Lookalike(char32_t c) {
  static const std::u32string kLatin = U"ABCEHKMOPTXacepoxy";
  static const std::u32string kCyr = U"АВСЕНКМОРТХ" U"асерох" U"у";
  const size_t i = kLatin.find(c);
  return i == std::u32string::npos ? 0 : kCyr[i];
}

// The Russian patch's text as Unicode: its glyphs, and Latin lookalikes in
// its words, as the Cyrillic letters they draw.
std::string RussianText(const std::string& text) {
  const std::u32string in = Utf8ToCodepoints(text);
  bool russian = false;
  for (char32_t c : in) russian = russian || RussianLetter(c);
  if (!russian) return text;
  std::string out;
  // Word by word: a word whose Latin letters are all lookalikes is Russian
  // ("<Assault>" and names in Latin stay).
  for (size_t a = 0; a < in.size();) {
    size_t b = a;
    const bool space = in[a] == U' ' || in[a] == U'\n' || in[a] == U'\t';
    while (b < in.size() && (in[b] == U' ' || in[b] == U'\n' || in[b] == U'\t') == space) ++b;
    bool all_lookalike = true;
    for (size_t i = a; i < b; ++i) {
      const char32_t c = in[i];
      if (c < 0x80 && ((c | 0x20) >= U'a' && (c | 0x20) <= U'z') && !Lookalike(c)) {
        all_lookalike = false;
      }
    }
    for (size_t i = a; i < b; ++i) {
      const char32_t c = in[i];
      char32_t to = RussianLetter(c);
      if (!to && all_lookalike) to = Lookalike(c);
      if (!to && c == U'3' && i + 1 < b && RussianLetter(in[i + 1])) to = U'З';
      AppendUtf8(out, to ? to : c);
    }
    a = b;
  }
  return out;
}

}  // namespace

std::string TranslationText(uint32_t language, const std::string& text) {
  const Translation* t = Find(language);
  return t ? t->Text(text) : text;
}

}  // namespace asura::ui
