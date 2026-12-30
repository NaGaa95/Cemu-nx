#pragma once

#include <cstdint>
#include <string>

// How many keys keys.txt has, without the example that Cemu puts there.
int cemu_countDiscKeys(const std::string &keysPath);
// Adds the keys in a text like that of keys.txt to it. Returns how many are new, or -1 when the text has none.
// written: whether the file could be saved.
int cemu_addDiscKeys(const std::string &text, const std::string &keysPath, bool &written);

uint64_t cemu_readContainerBaseTitleId(const std::string &path,
                                       const std::string &keysPath,
                                       std::string *error);
