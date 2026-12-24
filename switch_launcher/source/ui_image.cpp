#include "ui_image.h"

#include <SDL2/SDL_image.h>

#include <algorithm>
#include <cstdlib>
#include <memory>
#include <vector>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace ui {
namespace {

using Surface = std::unique_ptr<SDL_Surface, decltype(&SDL_FreeSurface)>;

Surface Own(SDL_Surface *surface) { return {surface, SDL_FreeSurface}; }
Surface Blank(int width, int height) { return Own(SDL_CreateRGBSurfaceWithFormat(0, width, height, 32, SDL_PIXELFORMAT_RGBA32)); }

// Every pixel is the average of four.
Surface Half(const SDL_Surface &source) {
  Surface half = Blank(source.w / 2, source.h / 2);
  for (int y = 0; half && y < half->h; ++y) {
    const Uint8 *top = (const Uint8 *)source.pixels + y * 2 * source.pitch, *bottom = top + source.pitch;
    Uint8 *out = (Uint8 *)half->pixels + y * half->pitch;
    for (int x = 0; x < half->w; ++x, top += 8, bottom += 8, out += 4) {
      const int alpha = top[3] + top[7] + bottom[3] + bottom[7];
      for (int c = 0; c < 3; ++c) {
        const int sum = top[c] * top[3] + top[c + 4] * top[7] + bottom[c] * bottom[3] + bottom[c + 4] * bottom[7];
        out[c] = (Uint8)(alpha ? sum / alpha : 0);
      }
      out[3] = (Uint8)(alpha / 4);
    }
  }
  return half;
}

} // namespace

SDL_Surface *LoadPicture(const std::string &path) {
  const int file = open(path.c_str(), O_RDONLY);
  if (file < 0) {
    return nullptr;
  }
  struct stat info{};
  std::vector<char> data(fstat(file, &info) == 0 && info.st_size > 0 && info.st_size <= 64 * 1024 * 1024 ? (size_t)info.st_size : 0);
  size_t size = 0;
  for (ssize_t count = 1; size < data.size() && count > 0; size += (size_t)std::max<ssize_t>(0, count)) {
    count = read(file, data.data() + size, data.size() - size);
  }
  close(file);
  if (!size || size != data.size()) {
    return nullptr;
  }
  const size_t dot = path.rfind('.'); // (a TGA is only known by its name)
  return IMG_LoadTyped_RW(SDL_RWFromConstMem(data.data(), (int)size), 1, dot == std::string::npos ? nullptr : path.c_str() + dot + 1);
}

SDL_Rect Fitted(int width, int height, const SDL_Rect &box) {
  if (width < 1 || height < 1 || box.w < 1 || box.h < 1) {
    return {box.x, box.y, 0, 0};
  }
  const bool tall = (long long)height * box.w > (long long)width * box.h;
  const int w = tall ? std::max(1, (int)((long long)width * box.h / height)) : box.w;
  const int h = tall ? box.h : std::max(1, (int)((long long)height * box.w / width));
  return {box.x + (box.w - w) / 2, box.y + (box.h - h) / 2, w, h};
}

SDL_Surface *Scaled(SDL_Surface *source, int width, int height) {
  Surface picture = Own(source && width > 0 && height > 0 ? SDL_ConvertSurfaceFormat(source, SDL_PIXELFORMAT_RGBA32, 0) : nullptr);
  while (picture && picture->w / 2 >= width && picture->h / 2 >= height) {
    picture = Half(*picture);
  }
  if (!picture || (picture->w == width && picture->h == height)) {
    return picture.release();
  }
  Surface scaled = Blank(width, height);
  return scaled && SDL_SoftStretchLinear(picture.get(), nullptr, scaled.get(), nullptr) == 0 ? scaled.release() : nullptr;
}

SDL_Surface *HomeMenuIcon(const std::string &path) {
  constexpr int side = 256, GRID = 6;
  const Surface loaded = Own(LoadPicture(path));
  if (!loaded || loaded->w > 8192 || loaded->h > 8192 || (Sint64)loaded->w * loaded->h > 16 * 1024 * 1024) {
    return nullptr;
  }
  const Surface image = Own(SDL_ConvertSurfaceFormat(loaded.get(), SDL_PIXELFORMAT_RGBA32, 0));
  Surface icon = Own(SDL_CreateRGBSurfaceWithFormat(0, side, side, 24, SDL_PIXELFORMAT_RGB24));
  if (!image || !icon) {
    return nullptr;
  }
  const int width = image->w, height = image->h;
  const auto add = [&](int x, int y, double(&sum)[4]) {
    const Uint8 *pixel = (const Uint8 *)image->pixels + (size_t)y * image->pitch + (size_t)x * 4;
    for (int c = 0; c < 3; ++c) {
      sum[c] += pixel[c] * pixel[3];
    }
    sum[3] += pixel[3];
  };

  // The picture's colors on a coarse grid, without its transparent pixels
  double cells[GRID][GRID][4]{}, all[4]{};
  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width; ++x) {
      add(x, y, cells[y * GRID / height][x * GRID / width]);
    }
  }
  for (const auto &row : cells) {
    for (const auto &cell : row) {
      for (int c = 0; c < 4; ++c) {
        all[c] += cell[c];
      }
    }
  }
  if (all[3] <= 0) {
    return nullptr;
  }
  const double weight = all[3] / (GRID * GRID) * .25;
  for (auto &row : cells) {
    for (auto &cell : row) {
      for (int c = 0; c < 3; ++c) {
        cell[c] = (cell[c] + all[c] / all[3] * weight) / (cell[3] + weight);
      }
    }
  }

  // Small pixel art gets pixels of one size.
  const int longer = std::max(width, height);
  const bool pixels = longer <= 64, square = std::abs(width - height) * 25 <= longer;
  const int shownWidth = pixels ? width * (side / longer) : square ? side : std::max(1, width * side / longer);
  const int shownHeight = pixels ? height * (side / longer) : square ? side : std::max(1, height * side / longer);
  const int left = (side - shownWidth) / 2, top = (side - shownHeight) / 2;
  for (int y = 0; y < side; ++y) {
    Uint8 *out = (Uint8 *)icon->pixels + (size_t)y * icon->pitch;
    const double v = std::clamp((y + .5) * GRID / side - .5, 0., GRID - 1.);
    const int row = std::min((int)v, GRID - 2);
    for (int x = 0; x < side; ++x, out += 3) {
      const double u = std::clamp((x + .5) * GRID / side - .5, 0., GRID - 1.);
      const int column = std::min((int)u, GRID - 2);
      double picture[4]{}, count = 0;
      const int px = x - left, py = y - top;
      if (px >= 0 && px < shownWidth && py >= 0 && py < shownHeight) {
        const int x0 = px * width / shownWidth, x1 = std::max(x0 + 1, (px + 1) * width / shownWidth);
        const int y0 = py * height / shownHeight, y1 = std::max(y0 + 1, (py + 1) * height / shownHeight);
        for (int sy = y0; sy < y1; ++sy) {
          for (int sx = x0; sx < x1; ++sx) {
            add(sx, sy, picture);
          }
        }
        count = (double)(x1 - x0) * (y1 - y0) * 255;
      }
      for (int c = 0; c < 3; ++c) {
        const double upper = cells[row][column][c] + (cells[row][column + 1][c] - cells[row][column][c]) * (u - column);
        const double lower = cells[row + 1][column][c] + (cells[row + 1][column + 1][c] - cells[row + 1][column][c]) * (u - column);
        double value = (upper + (lower - upper) * (v - row)) * .8;
        if (count > 0) {
          value = picture[c] / count + value * (1 - picture[3] / count);
        }
        out[c] = (Uint8)std::clamp(value + .5, 0., 255.);
      }
    }
  }
  return icon.release();
}

} // namespace ui
