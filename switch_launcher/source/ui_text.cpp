#include "ui_text.h"

#include <SDL2/SDL_ttf.h>
#include <switch.h>

#include <algorithm>
#include <climits>
#include <cmath>
#include <iterator>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ui {
namespace {

using Surface = std::unique_ptr<SDL_Surface, decltype(&SDL_FreeSurface)>;

struct Face {
  PlSharedFontType type;
  PlFontData data{};
  std::map<int, TTF_Font *> sizes;
};

struct TextKey {
  int size;
  Uint32 color;
  std::string text;
  bool operator==(const TextKey &other) const { return size == other.size && color == other.color && text == other.text; }
};

struct TextKeyHash {
  size_t operator()(const TextKey &key) const {
    size_t hash = std::hash<std::string>{}(key.text);
    hash ^= (size_t)key.size + 0x9e3779b9 + (hash << 6) + (hash >> 2);
    hash ^= (size_t)key.color + 0x9e3779b9 + (hash << 6) + (hash >> 2);
    return hash;
  }
};

struct Drawn {
  SDL_Texture *texture;
  float width, height;
  float rise; // how far another font reaches above the first one's line
  size_t bytes;
  Uint64 use;
};

struct Measured {
  int width;
  Uint64 use;
};

// A part of a text that one font has.
struct Run {
  size_t face;
  std::string text;
};

constexpr size_t DRAWN_LIMIT = 512, MEASURED_LIMIT = 2048;

SDL_Renderer *g_renderer = nullptr;
std::vector<Face> g_faces;
float g_scale = 1;
std::unordered_map<TextKey, Drawn, TextKeyHash> g_drawn;
std::unordered_map<TextKey, Measured, TextKeyHash> g_measured; // (without a colour)
size_t g_drawnBytes = 0;
Uint64 g_use = 0;

// 12 MB up to 1080p. A page's text takes four times as much at 4K.
size_t DrawnBudget() {
  const float scale = std::max(1.f, g_scale / 1.5f);
  return (size_t)(12 * 1024 * 1024 * scale * scale);
}

int Units(int pixels) { return (int)std::ceil(pixels / g_scale); }

TTF_Font *FontAt(size_t face, int size) {
  if (face >= g_faces.size()) {
    return nullptr;
  }
  auto [font, added] = g_faces[face].sizes.try_emplace(size, nullptr);
  if (added) {
    if (SDL_RWops *data = SDL_RWFromConstMem(g_faces[face].data.address, (int)g_faces[face].data.size)) {
      font->second = TTF_OpenFontRW(data, 1, (int)std::lround(size * g_scale));
    }
  }
  return font->second;
}

size_t FaceFor(Uint32 character, int size) {
  // The first font has all of Latin.
  if (character >= 0x250) {
    for (size_t face = 0; face < g_faces.size(); ++face) {
      TTF_Font *font = FontAt(face, size);
      if (font && TTF_GlyphIsProvided32(font, character)) {
        return face;
      }
    }
  }
  return 0;
}

std::vector<Run> Runs(const char *text, int size) {
  std::vector<Run> runs;
  while (*text) {
    const unsigned char lead = (unsigned char)*text;
    const int length = lead < 0x80 ? 1 : lead < 0xe0 ? 2 : lead < 0xf0 ? 3 : 4;
    Uint32 character = length == 1 ? lead : lead & (0x7f >> length);
    int used = 1;
    for (; used < length && ((unsigned char)text[used] & 0xc0) == 0x80; ++used) {
      character = (character << 6) | ((unsigned char)text[used] & 0x3f);
    }
    const size_t face = FaceFor(character, size);
    if (runs.empty() || runs.back().face != face) {
      runs.push_back({face, {}});
    }
    runs.back().text.append(text, used);
    text += used;
  }
  return runs;
}

// In output pixels.
Surface Render(const char *text, int size, SDL_Color color, int &rise) {
  std::vector<std::pair<Surface, int>> parts; // with their height above the baseline
  int width = 0, above = 0, below = 0;
  for (const Run &run : Runs(text, size)) {
    TTF_Font *font = FontAt(run.face, size);
    Surface part{font ? TTF_RenderUTF8_Blended(font, run.text.c_str(), color) : nullptr, SDL_FreeSurface};
    if (part) {
      const int ascent = TTF_FontAscent(font);
      width += part->w;
      above = std::max(above, ascent);
      below = std::max(below, part->h - ascent);
      parts.emplace_back(std::move(part), ascent);
    }
  }
  rise = above - TTF_FontAscent(FontAt(0, size));
  if (parts.size() == 1) {
    return std::move(parts.front().first);
  }
  Surface whole{parts.empty() ? nullptr : SDL_CreateRGBSurfaceWithFormat(0, width, above + below, 32, SDL_PIXELFORMAT_ARGB8888),
                SDL_FreeSurface};
  int x = 0;
  for (size_t i = 0; whole && i < parts.size(); ++i) {
    SDL_Surface *part = parts[i].first.get();
    SDL_Rect place{x, above - parts[i].second, part->w, part->h};
    SDL_SetSurfaceBlendMode(part, SDL_BLENDMODE_NONE);
    SDL_BlitSurface(part, nullptr, whole.get(), &place);
    x += part->w;
  }
  return whole;
}

template <typename Cache>
auto Oldest(Cache &cache) {
  return std::min_element(cache.begin(), cache.end(), [](const auto &a, const auto &b) { return a.second.use < b.second.use; });
}

void Remember(const TextKey &key, int width) {
  if (g_measured.size() >= MEASURED_LIMIT) {
    g_measured.erase(Oldest(g_measured));
  }
  g_measured.insert_or_assign(TextKey{key.size, 0, key.text}, Measured{width, ++g_use});
}

void CloseFaces(std::vector<Face> &faces) {
  for (Face &face : faces) {
    for (auto &[size, font] : face.sizes) {
      if (font) {
        TTF_CloseFont(font);
      }
    }
  }
  faces.clear();
}

} // namespace

bool OpenFonts(SDL_Renderer *renderer, std::string_view language, float scale) {
  const PlSharedFontType first = language == "zh-Hans"   ? PlSharedFontType_ChineseSimplified
                                 : language == "zh-Hant" ? PlSharedFontType_ChineseTraditional
                                 : language == "ko"      ? PlSharedFontType_KO
                                                         : PlSharedFontType_Standard;
  g_renderer = renderer;
  if (!g_faces.empty() && g_faces.front().type == first && g_scale == scale) {
    return true;
  }
  std::vector<Face> faces;
  for (PlSharedFontType type : {first, PlSharedFontType_Standard, PlSharedFontType_ChineseSimplified, PlSharedFontType_ExtChineseSimplified,
                                PlSharedFontType_ChineseTraditional, PlSharedFontType_KO, PlSharedFontType_NintendoExt}) {
    Face face{type, {}, {}};
    const bool usable = R_SUCCEEDED(plGetSharedFontByType(&face.data, type)) && face.data.address && face.data.size && face.data.size <= INT_MAX;
    if (usable && (faces.empty() || type != first)) {
      faces.push_back(std::move(face));
    }
    if (faces.empty()) {
      return false;
    }
  }
  CloseFonts();
  g_faces = std::move(faces);
  g_scale = scale;
  return FontAt(0, 20) != nullptr;
}

void CloseFonts() {
  ClearText();
  CloseFaces(g_faces);
}

void ClearText() {
  for (auto &entry : g_drawn) {
    SDL_DestroyTexture(entry.second.texture);
  }
  g_drawn.clear();
  g_measured.clear();
  g_drawnBytes = 0;
  g_use = 0;
}

void DrawText(float x, float y, const char *text, int size, SDL_Color color) {
  if (!text || !*text || !FontAt(0, size)) {
    return;
  }
  const Uint32 packed = color.r | (Uint32)color.g << 8 | (Uint32)color.b << 16 | (Uint32)color.a << 24;
  TextKey key{size, packed, text};
  auto found = g_drawn.find(key);
  if (found == g_drawn.end()) {
    int rise = 0;
    const Surface surface = Render(text, size, color, rise);
    SDL_Texture *texture = surface ? SDL_CreateTextureFromSurface(g_renderer, surface.get()) : nullptr;
    if (!texture) {
      return;
    }
    const size_t bytes = (size_t)surface->w * surface->h * 4;
    while (!g_drawn.empty() && (g_drawn.size() >= DRAWN_LIMIT || g_drawnBytes + bytes > DrawnBudget())) {
      const auto oldest = Oldest(g_drawn);
      SDL_DestroyTexture(oldest->second.texture);
      g_drawnBytes -= oldest->second.bytes;
      g_drawn.erase(oldest);
    }
    Remember(key, Units(surface->w));
    found = g_drawn.emplace(std::move(key), Drawn{texture, surface->w / g_scale, surface->h / g_scale, rise / g_scale, bytes, 0}).first;
    g_drawnBytes += bytes;
  }
  Drawn &drawn = found->second;
  drawn.use = ++g_use;
  const SDL_FRect place{x, y - drawn.rise, drawn.width, drawn.height};
  SDL_RenderCopyF(g_renderer, drawn.texture, nullptr, &place);
}

int MeasureText(const char *text, int size) {
  if (!text || !*text || !FontAt(0, size)) {
    return 0;
  }
  const TextKey key{size, 0, text};
  if (auto found = g_measured.find(key); found != g_measured.end()) {
    found->second.use = ++g_use;
    return found->second.width;
  }
  int width = 0;
  for (const Run &run : Runs(text, size)) {
    int part = 0;
    if (TTF_Font *font = FontAt(run.face, size); font && TTF_SizeUTF8(font, run.text.c_str(), &part, nullptr) == 0) {
      width += part;
    }
  }
  width = Units(width);
  Remember(key, width);
  return width;
}

int TextHeight(int size) {
  TTF_Font *font = FontAt(0, size);
  return font ? Units(TTF_FontHeight(font)) : 0;
}

} // namespace ui
