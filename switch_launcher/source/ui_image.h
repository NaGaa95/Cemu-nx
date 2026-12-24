#pragma once

#include <SDL2/SDL.h>

#include <string>

// Pictures before they become textures. All are null when something is missing.
namespace ui {

// Any format of SDL_image. (Its own loader asks the card for a few bytes at a time.)
SDL_Surface *LoadPicture(const std::string &path);

// The largest place of a picture's shape in the middle of a box.
SDL_Rect Fitted(int width, int height, const SDL_Rect &box);
// An RGBA32 copy in another size. (SDL's own scaler picks single pixels.)
SDL_Surface *Scaled(SDL_Surface *source, int width, int height);
// A file as an icon of the HOME Menu, 256x256 in RGB24: the whole picture, on its own blurred colors where it leaves room.
SDL_Surface *HomeMenuIcon(const std::string &path);

} // namespace ui
