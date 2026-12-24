#pragma once

#include "file_ops.h"

#include <cstdint>
#include <string>
#include <vector>

struct CemuInstallable {
  std::string folder;
  uint64_t titleId;
};

// Extracted titles (folders with code/app.xml): the folder itself, or up to two levels below it, so that one folder
// with a game, its update and its DLC installs at once.
std::vector<CemuInstallable> cemu_findInstallable(const std::string &folder, size_t most = 64);

// Copies a title into mlc01. An installed one is replaced once the copy is complete.
bool cemu_installTitle(const CemuInstallable &title, const std::string &mlcRoot, FileCopy &copy, std::string &error);
