#pragma once

#include <SDL2/SDL.h>

#include <string_view>

// The text ui_kit draws and measures, in the console's shared fonts. The language's own font comes first, the others
// stand in for the characters it lacks (a Korean title in an English launcher).
namespace ui {

// language: "zh-Hans", "zh-Hant", "ko", or any other. scale: how many output pixels a layout unit has.
// Keeps what is open when neither has changed. False leaves the fonts as they were.
bool OpenFonts(SDL_Renderer *renderer, std::string_view language, float scale);
void CloseFonts();
// Forgets the drawn and measured texts.
void ClearText();

void DrawText(float x, float y, const char *text, int size, SDL_Color color);
int MeasureText(const char *text, int size);
int TextHeight(int size);

} // namespace ui
