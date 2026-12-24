#include "install.h"
#include "tinyxml2.h"

#include <sys/stat.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <strings.h>

namespace {

bool isFolder(const std::string &path) {
  struct stat info{};
  return stat(path.c_str(), &info) == 0 && S_ISDIR(info.st_mode);
}

// path: below a device's root
bool makeFolders(const std::string &path) {
  for (size_t slash = path.find('/', path.find(":/") + 2); slash != std::string::npos; slash = path.find('/', slash + 1))
    mkdir(path.substr(0, slash).c_str(), 0777);
  mkdir(path.c_str(), 0777);
  return isFolder(path);
}

uint64_t readTitleId(const std::string &appXml) {
  tinyxml2::XMLDocument document;
  if (document.LoadFile(appXml.c_str()) != tinyxml2::XML_SUCCESS)
    return 0;
  const auto *app = document.FirstChildElement("app");
  const auto *element = app ? app->FirstChildElement("title_id") : nullptr;
  const char *text = element ? element->GetText() : nullptr;
  const uint64_t titleId = text ? strtoull(text, nullptr, 16) : 0;
  return titleId >> 48 == 0x0005 ? titleId : 0;
}

void collect(const std::string &folder, unsigned depth, size_t most, std::vector<CemuInstallable> &found) {
  std::vector<FolderEntry> entries;
  ListFolder(folder, entries);
  std::sort(entries.begin(), entries.end(), [](const FolderEntry &a, const FolderEntry &b) { return a.name < b.name; });
  for (const FolderEntry &entry : entries) {
    if (entry.folder && !strcasecmp(entry.name.c_str(), "code") && found.size() < most) {
      if (const uint64_t titleId = readTitleId(folder + "/code/app.xml"))
        found.push_back({folder, titleId});
      return;
    }
  }
  for (const FolderEntry &entry : entries)
    if (depth && entry.folder && entry.name[0] != '.' && found.size() < most)
      collect(folder + "/" + entry.name, depth - 1, most, found);
}

} // namespace

std::vector<CemuInstallable> cemu_findInstallable(const std::string &folder, size_t most) {
  std::vector<CemuInstallable> found;
  collect(folder.size() > 1 && folder.back() == '/' ? folder.substr(0, folder.size() - 1) : folder, 2, most, found);
  return found;
}

bool cemu_installTitle(const CemuInstallable &title, const std::string &mlcRoot, FileCopy &copy, std::string &error) {
  const uint32_t high = (uint32_t)(title.titleId >> 32);
  const bool system = high == 0x00050010 || high == 0x00050030;
  char highName[9], lowName[9];
  snprintf(highName, sizeof(highName), "%08x", (unsigned)high);
  snprintf(lowName, sizeof(lowName), "%08x", (unsigned)title.titleId);
  const std::string parent = mlcRoot + (system ? "/sys/title/" : "/usr/title/") + highName;
  const std::string destination = parent + "/" + lowName;
  const std::string stage = parent + "/." + lowName + ".install.tmp", backup = parent + "/." + lowName + ".install.old";
  if (!makeFolders(parent)) {
    error = "Could not create the MLC title directory";
    return false;
  }
  // (what an installation that was cut off has left)
  if (!isFolder(destination))
    rename(backup.c_str(), destination.c_str());
  if (!RemoveTree(backup) || !RemoveTree(stage)) {
    error = "Could not remove a stale partial installation";
    return false;
  }
  copy.only = {"code", "content", "meta"};
  if (!copy.Run(title.folder, stage)) {
    error = copy.Error();
    return false;
  }
  const bool replaces = isFolder(destination);
  if ((replaces && rename(destination.c_str(), backup.c_str()) != 0) || rename(stage.c_str(), destination.c_str()) != 0) {
    if (replaces && !isFolder(destination))
      rename(backup.c_str(), destination.c_str());
    RemoveTree(stage);
    error = "Could not replace the installed title";
    return false;
  }
  RemoveTree(backup);
  return true;
}
