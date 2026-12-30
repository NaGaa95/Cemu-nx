#include "shader_packs.h"
#include "file_ops.h"

#include <switch.h>
#include <curl/curl.h>
#include <rapidjson/reader.h>
#include <rapidjson/memorystream.h>
#include <zlib.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <set>
#include <string_view>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

// The precompiled native shaders: uam's for deko3d on the Switch, UAM2's for drako3d on the Switch 2.
#if defined(__SWITCH2__)
#define NATIVE_CACHE_DIRECTORY "shaderCache/driver/drako3d/"
#define NATIVE_PACK_DIRECTORY "drako/"
#define NATIVE_FULL_PACK "UAM2-Drako-Shaders-Pack.zip"
#else
#define NATIVE_CACHE_DIRECTORY "shaderCache/driver/deko3d/"
#define NATIVE_PACK_DIRECTORY "deko/"
#define NATIVE_FULL_PACK "UAM-Deko-Shaders-Pack.zip"
#endif
// (DKShader.cpp's CACHE_VERSION)
#define NATIVE_CACHE_VERSION 2
#define NATIVE_CACHE_FILE "/v2/shaders.bin"

namespace ShaderPacks {
namespace {

constexpr char repository[] = "https://raw.githubusercontent.com/NaGaa95/Cemu-nx/main/shader_packs_v2/";
constexpr char transferableRepository[] = "https://raw.githubusercontent.com/chriztr/cemu_shader_and_pipeline_caches/main/";
constexpr char fullArchive[] = "https://github.com/chriztr/cemu_shader_and_pipeline_caches/releases/latest/download/shaders.zip";
constexpr char nativeArchives[] = "https://github.com/NaGaa95/Cemu-nx/releases/download/shader-packs-v2/";
constexpr uint64_t maxArchive = 4ULL * 1024 * 1024 * 1024 - 1;
constexpr uint64_t maxCache = 1024ULL * 1024 * 1024;
constexpr uint64_t maxExtracted = 8ULL * 1024 * 1024 * 1024;
constexpr char noRoom[] = "The destination does not have enough free space.";
using File = std::unique_ptr<FILE, decltype(&std::fclose)>;

bool HasRoom(const std::string &path, uint64_t bytes) {
  struct statvfs info{};
  return statvfs(path.c_str(), &info) != 0 || !info.f_frsize || uint64_t(info.f_bavail) * info.f_frsize >= bytes;
}

uint16_t Read16(const uint8_t *p) { return p[0] | (uint16_t(p[1]) << 8); }
uint32_t Read32(const uint8_t *p) { return Read16(p) | (uint32_t(Read16(p + 2)) << 16); }
uint64_t Read64(const uint8_t *p) { return Read32(p) | (uint64_t(Read32(p + 4)) << 32); }

bool TitleId(std::string_view value, uint64_t &id) {
  if (value.size() != 16) return false;
  id = 0;
  for (char c : value) {
    unsigned digit = c >= '0' && c <= '9' ? c - '0' :
                     c >= 'a' && c <= 'f' ? c - 'a' + 10 : 16;
    if (digit == 16) return false;
    id = id * 16 + digit;
  }
  return id != 0;
}

bool CacheName(std::string_view name, uint64_t &id, bool &pipeline) {
  if (name.size() < 16 || !TitleId(name.substr(0, 16), id)) return false;
  pipeline = name.substr(16) == "_vkpipeline.bin";
  return pipeline || name.substr(16) == "_shaders.bin";
}

bool ReadAt(FILE *file, uint64_t offset, void *buffer, size_t size) {
  return offset <= uint64_t(std::numeric_limits<off_t>::max()) &&
         fseeko(file, static_cast<off_t>(offset), SEEK_SET) == 0 &&
         fread(buffer, 1, size, file) == size;
}

bool ValidFileCache(const std::string &path, uint32_t expected, uint32_t alternate) {
  struct stat st{};
  if (lstat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 128) return false;
  File file(fopen(path.c_str(), "rb"), &std::fclose);
  std::array<uint8_t, 28> header{};
  if (!file || !ReadAt(file.get(), 0, header.data(), header.size())) return false;
  const uint32_t magic = Read32(header.data());
  const uint32_t version = Read32(header.data() + 4);
  const uint64_t data = Read64(header.data() + 8);
  const uint64_t table = Read64(header.data() + 16);
  const uint32_t tableSize = Read32(header.data() + 24);
  const uint64_t size = uint64_t(st.st_size);
  return (magic == 0x8371b695 || magic == 0x8371b696) &&
         (version == expected || version == alternate) &&
         data >= header.size() && data <= size && table <= size - data &&
         tableSize >= 32 && tableSize % 32 == 0 && tableSize <= size - data - table;
}

bool ValidCache(const std::string &path, uint64_t title, bool pipeline) {
  const uint32_t expected = uint32_t(title >> 32) + uint32_t(title) * 3 + 1 +
                            (pipeline ? 0 : 0xe97af1adu);
  return ValidFileCache(path, expected, pipeline ? expected : 2);
}

// path: below a device's root
bool MakeDirectories(const std::string &path) {
  for (size_t slash = path.find('/', path.find(":/") + 2); slash != std::string::npos; slash = path.find('/', slash + 1))
    mkdir(path.substr(0, slash).c_str(), 0777);
  struct stat st{};
  return mkdir(path.c_str(), 0777) == 0 || (errno == EEXIST && stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode));
}

struct Staging {
  std::string directory;
  std::vector<std::string> paths;
  ~Staging() {
    for (const auto &path : paths) remove(path.c_str());
    if (!directory.empty()) rmdir(directory.c_str());
  }
  bool Create(const std::string &cacheDir) {
    if (!MakeDirectories(cacheDir)) return false;
    const auto tick = static_cast<unsigned long long>(armGetSystemTick());
    for (unsigned attempt = 0; attempt < 32; ++attempt) {
      char name[64];
      snprintf(name, sizeof(name), "/.shader-download-%016llx-%u", tick, attempt);
      const std::string path = cacheDir + name;
      if (mkdir(path.c_str(), 0777) == 0) {
        directory = path;
        return true;
      }
      if (errno != EEXIST) return false;
    }
    return false;
  }
  std::string Path(const std::string &name) {
    paths.push_back(directory + "/" + name);
    return paths.back();
  }
  void Keep(const std::string &path) {
    paths.erase(std::remove(paths.begin(), paths.end(), path), paths.end());
  }
};

struct Transfer {
  FILE *file = nullptr;
  std::string *body = nullptr;
  uint64_t limit = 0;
  const std::atomic_bool *cancel = nullptr;
  Progress *progress = nullptr;
  std::string folder;   // of the file
  unsigned space = 1;   // how many times its size is needed there
  uint64_t start = 0, written = 0;
  bool full = false, writeFailed = false;
};

size_t WriteDownload(void *data, size_t size, size_t count, void *context) {
  auto &transfer = *static_cast<Transfer *>(context);
  const size_t bytes = size * count;
  if (transfer.cancel->load() || bytes > transfer.limit - transfer.written) return 0;
  if (!transfer.file) transfer.body->append(static_cast<const char *>(data), bytes);
  else if (fwrite(data, 1, bytes, transfer.file) != bytes) { transfer.writeFailed = true; return 0; }
  transfer.written += bytes;
  return bytes;
}

int DownloadProgress(void *context, curl_off_t total, curl_off_t, curl_off_t, curl_off_t) {
  auto &transfer = *static_cast<Transfer *>(context);
  if (transfer.progress) {
    transfer.progress->current = transfer.written;
    if (total > 0 && transfer.progress->total != transfer.start + uint64_t(total)) {
      transfer.progress->total = transfer.start + uint64_t(total);
      transfer.full = !HasRoom(transfer.folder, uint64_t(total) * transfer.space);
    }
  }
  return transfer.full || transfer.cancel->load() ? 1 : 0;
}

enum class Attempt { Complete, Interrupted, Failed };   // Interrupted: worth another one

// One attempt to get what is missing.
Attempt Fetch(const std::string &url, Transfer &transfer, std::string &error) {
  CURL *curl = curl_easy_init();
  if (!curl) { error = "Could not start the download."; return Attempt::Failed; }
  transfer.start = transfer.written;
  char message[CURL_ERROR_SIZE]{};
  curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
  curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
  curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
#if LIBCURL_VERSION_NUM >= 0x075500
  curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "https");
  curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "https");
#else
  curl_easy_setopt(curl, CURLOPT_PROTOCOLS, CURLPROTO_HTTPS);
  curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS, CURLPROTO_HTTPS);
#endif
  curl_easy_setopt(curl, CURLOPT_USERAGENT, "Cemu-Launcher/" CEMU_SWITCH_VERSION);
  curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
  curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1024L);
  curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 30L);
  curl_easy_setopt(curl, CURLOPT_FAILONERROR, 1L);
  curl_easy_setopt(curl, CURLOPT_RESUME_FROM_LARGE, static_cast<curl_off_t>(transfer.start));
  curl_easy_setopt(curl, CURLOPT_MAXFILESIZE_LARGE, static_cast<curl_off_t>(transfer.limit));
  curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, WriteDownload);
  curl_easy_setopt(curl, CURLOPT_WRITEDATA, &transfer);
  curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
  curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, DownloadProgress);
  curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &transfer);
  curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, message);
  const CURLcode result = curl_easy_perform(curl);
  long response = 0;
  curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &response);
  curl_easy_cleanup(curl);
  if (result == CURLE_OK) return Attempt::Complete;
  error = transfer.full ? noRoom : transfer.writeFailed ? "Could not write the download to storage." :
          message[0] ? message : "Could not download the shader pack.";
  if (transfer.full || transfer.writeFailed || transfer.cancel->load()) return Attempt::Failed;
  if (result == CURLE_RANGE_ERROR || response == 416) {   // (the server only gives the whole file)
    if (transfer.file) rewind(transfer.file);
    transfer.written = 0;
    return Attempt::Interrupted;
  }
  const bool refused = result == CURLE_HTTP_RETURNED_ERROR && response < 500 && response != 408 && response != 429;
  return refused || result == CURLE_PEER_FAILED_VERIFICATION || result == CURLE_FILESIZE_EXCEEDED ? Attempt::Failed : Attempt::Interrupted;
}

bool Download(const std::string &url, Transfer &transfer, std::string &error) {
  for (int inVain = 0;;) {
    const uint64_t before = transfer.written;
    const Attempt attempt = Fetch(url, transfer, error);
    if (attempt != Attempt::Interrupted || !transfer.file) return attempt == Attempt::Complete;
    inVain = transfer.written > before ? 1 : inVain + 1;
    if (inVain >= 8) return false;
    for (int tenths = inVain * 10; tenths > 0; --tenths) {
      if (transfer.cancel->load()) return false;
      svcSleepThread(100'000'000);
    }
  }
}

bool DownloadFile(const std::string &url, const std::string &path, uint64_t limit, unsigned space,
                  Progress &progress, const std::atomic_bool &cancel, std::string &error) {
  File file(fopen(path.c_str(), "wb"), &std::fclose);
  if (!file) { error = "Could not create the download file."; return false; }
  setvbuf(file.get(), nullptr, _IOFBF, 1024 * 1024);   // (curl hands over 16 KiB at a time)
  progress.phase = Phase::Downloading;
  progress.current = 0;
  progress.total = 0;
  Transfer transfer;
  transfer.file = file.get();
  transfer.limit = limit;
  transfer.cancel = &cancel;
  transfer.progress = &progress;
  transfer.folder = path.substr(0, path.rfind('/'));
  transfer.space = space;
  bool ok = Download(url, transfer, error);
  if (ok) {
    ok = fflush(file.get()) == 0 && fsync(fileno(file.get())) == 0;
    if (fclose(file.release()) != 0) ok = false;
    if (!ok) error = "Could not write the download to storage.";
  }
  return ok;
}

struct Entry {
  std::string name;
  std::string staged;
  std::string backup;
  std::string target;
  uint64_t title = 0;
  bool pipeline = false;
  enum class Kind { Transferable, Deko } kind = Kind::Transferable;
  bool hadOld = false;
  bool backedUp = false;
  bool installed = false;
};

bool CachePath(std::string name, Type type, Entry &entry) {
  constexpr std::string_view root = "switch/cemu/cache/";
  if (name.compare(0, root.size(), root) == 0) name.erase(0, root.size());
  constexpr std::string_view transferable = "shaderCache/transferable/";
  constexpr std::string_view deko = NATIVE_CACHE_DIRECTORY;
  if (name.compare(0, transferable.size(), transferable) == 0) {
    if (!CacheName(std::string_view(name).substr(transferable.size()), entry.title, entry.pipeline) ||
        (type == Type::Deko && entry.pipeline)) return false;
  } else if (type == Type::Deko && name.compare(0, deko.size(), deko) == 0) {
    const auto rest = std::string_view(name).substr(deko.size());
    if (rest.size() != 31 || !TitleId(rest.substr(0, 16), entry.title) || rest.substr(16) != NATIVE_CACHE_FILE) return false;
    entry.kind = Entry::Kind::Deko;
  } else return false;
  entry.name = std::move(name);
  return true;
}

bool ValidEntry(const Entry &entry) {
  switch (entry.kind) {
  case Entry::Kind::Deko: return ValidFileCache(entry.staged, NATIVE_CACHE_VERSION, NATIVE_CACHE_VERSION);
  default: return ValidCache(entry.staged, entry.title, entry.pipeline);
  }
}

bool ExtractEntry(FILE *archive, uint64_t offset, uint32_t compressed, uint32_t size,
                  uint32_t expectedCrc, uint16_t method, const std::string &path,
                  const std::atomic_bool &cancel) {
  if (fseeko(archive, static_cast<off_t>(offset), SEEK_SET) != 0) return false;
  File file(fopen(path.c_str(), "wb"), &std::fclose);
  if (!file) return false;
  std::vector<uint8_t> input(64 * 1024), output(64 * 1024);
  z_stream stream{};
  if (method == 8 && inflateInit2(&stream, -MAX_WBITS) != Z_OK) return false;
  uint64_t written = 0;
  uLong crc = crc32(0, Z_NULL, 0);
  int status = Z_OK;
  bool ok = true;
  uint32_t remaining = compressed;
  while (remaining && ok && !cancel.load()) {
    const size_t bytes = std::min<size_t>(remaining, input.size());
    if (fread(input.data(), 1, bytes, archive) != bytes) { ok = false; break; }
    remaining -= static_cast<uint32_t>(bytes);
    stream.next_in = input.data();
    stream.avail_in = static_cast<uInt>(bytes);
    do {
      size_t have = bytes;
      const uint8_t *data = input.data();
      if (method == 8) {
        stream.next_out = output.data();
        stream.avail_out = static_cast<uInt>(output.size());
        status = inflate(&stream, Z_NO_FLUSH);
        have = output.size() - stream.avail_out;
        data = output.data();
        if (status == Z_BUF_ERROR && stream.avail_in == 0 && remaining) break;
        if (status != Z_OK && status != Z_STREAM_END) { ok = false; break; }
      }
      if (have > size - written || fwrite(data, 1, have, file.get()) != have) { ok = false; break; }
      crc = crc32(crc, data, static_cast<uInt>(have));
      written += have;
      if (method == 0 || status == Z_STREAM_END) break;
    } while (ok && (stream.avail_in || stream.avail_out == 0) && !cancel.load());
    if (method == 8 && status == Z_STREAM_END) break;
  }
  ok = ok && !cancel.load() && remaining == 0 && written == size && crc == expectedCrc &&
       (method == 0 ? compressed == size : status == Z_STREAM_END && stream.avail_in == 0);
  if (method == 8) inflateEnd(&stream);
  if (ok) ok = fflush(file.get()) == 0 && fsync(fileno(file.get())) == 0;
  if (fclose(file.release()) != 0) ok = false;
  return ok;
}

bool ExtractArchive(const std::string &path, Staging &staging, std::vector<Entry> &entries,
                    Progress &progress, const std::atomic_bool &cancel, std::string &error,
                    Type type, uint64_t requestedTitle) {
  File file(fopen(path.c_str(), "rb"), &std::fclose);
  struct stat st{};
  if (!file || fstat(fileno(file.get()), &st) != 0 || st.st_size < 22) return false;
  const uint64_t length = uint64_t(st.st_size);
  std::vector<uint8_t> tail(static_cast<size_t>(std::min<uint64_t>(length, 65557)));
  if (!ReadAt(file.get(), length - tail.size(), tail.data(), tail.size())) return false;
  size_t end = tail.size();
  for (size_t i = tail.size() - 22 + 1; i-- > 0;) {
    if (Read32(tail.data() + i) == 0x06054b50 && Read16(tail.data() + i + 20) == tail.size() - i - 22) { end = i; break; }
  }
  if (end == tail.size()) return false;
  const auto *eocd = tail.data() + end;
  const uint16_t count = Read16(eocd + 10);
  const uint64_t central = Read32(eocd + 16);
  const uint64_t centralSize = Read32(eocd + 12);
  const uint64_t eocdOffset = length - tail.size() + end;
  if (Read16(eocd + 4) || Read16(eocd + 6) || Read16(eocd + 8) != count ||
      !count || count > 20000 || central > eocdOffset || centralSize > eocdOffset - central) return false;
  // (read at once: the headers are small)
  std::vector<uint8_t> directory(static_cast<size_t>(centralSize));
  if (!ReadAt(file.get(), central, directory.data(), directory.size())) return false;
  std::set<std::string> names;
  uint64_t cursor = 0, extracted = 0, needed = 0;
  for (uint64_t at = 0; at + 46 <= centralSize;) {
    const auto *header = directory.data() + at;
    needed += Read32(header + 24);
    at += 46u + Read16(header + 28) + Read16(header + 30) + Read16(header + 32);
  }
  if (!HasRoom(path.substr(0, path.rfind('/')), needed)) { error = noRoom; return false; }
  progress.phase = Phase::Extracting;
  progress.current = 0;
  progress.total = count;
  for (unsigned i = 0; i < count && !cancel.load(); ++i) {
    const auto *header = directory.data() + cursor;
    if (centralSize - cursor < 46 || Read32(header) != 0x02014b50) return false;
    const uint16_t flags = Read16(header + 8), method = Read16(header + 10);
    const uint32_t compressed = Read32(header + 20), size = Read32(header + 24);
    const uint16_t nameSize = Read16(header + 28);
    const uint64_t recordSize = 46u + nameSize + Read16(header + 30) + Read16(header + 32);
    if (recordSize > centralSize - cursor || nameSize > 128 || !nameSize ||
        (flags & 1) || (method != 0 && method != 8) || Read16(header + 34)) return false;
    std::string name(reinterpret_cast<const char *>(header) + 46, nameSize);
    cursor += recordSize;
    progress.current = i + 1;
    if (name == "shaderCache/" || name == "shaderCache/transferable/") continue;
    Entry entry;
    if (!CachePath(std::move(name), type, entry) || !names.insert(entry.name).second ||
        (requestedTitle && entry.title != requestedTitle) ||
        size > maxCache || size > maxExtracted - extracted) return false;
    const uint64_t local = Read32(header + 42);
    std::array<uint8_t, 30> localHeader{};
    if (local > central || localHeader.size() > central - local ||
        !ReadAt(file.get(), local, localHeader.data(), localHeader.size()) || Read32(localHeader.data()) != 0x04034b50 ||
        (Read16(localHeader.data() + 6) & 1) || Read16(localHeader.data() + 8) != method) return false;
    const uint64_t offset = local + 30 + Read16(localHeader.data() + 26) + Read16(localHeader.data() + 28);
    if (offset > central || compressed > central - offset) return false;
    entry.staged = staging.Path(std::to_string(entries.size()));
    if (!ExtractEntry(file.get(), offset, compressed, size, Read32(header + 16), method, entry.staged, cancel) ||
        !ValidEntry(entry)) {
      error = "The shader archive contains a damaged cache.";
      return false;
    }
    extracted += size;
    entries.push_back(std::move(entry));
  }
  for (const auto &entry : entries) {
    char title[17];
    snprintf(title, sizeof(title), "%016llx", static_cast<unsigned long long>(entry.title));
    const std::string transferable = "shaderCache/transferable/" + std::string(title);
    bool complete = names.count(transferable + "_shaders.bin");
    if (type == Type::Deko)
      complete = complete && names.count(NATIVE_CACHE_DIRECTORY + std::string(title) + NATIVE_CACHE_FILE);
    else
      complete = complete && names.count(transferable + "_vkpipeline.bin");
    if (!complete) { error = "The shader archive contains an incomplete game pack."; return false; }
  }
  return !cancel.load() && cursor == centralSize && !entries.empty();
}

bool InstallEntries(const std::string &cacheDir, Staging &staging, std::vector<Entry> &entries,
                    Progress &progress, const std::atomic_bool &cancel, std::string &error) {
  for (auto &entry : entries) {
    entry.target = cacheDir + "/" + entry.name;
    const auto destination = entry.target.substr(0, entry.target.rfind('/'));
    if (!MakeDirectories(destination)) {
      error = "Could not create the shader-cache folder: " + destination + " (" + std::strerror(errno) + ")";
      return false;
    }
    entry.backup = staging.Path(std::to_string(&entry - entries.data()) + ".old");
    struct stat st{};
    entry.hadOld = lstat(entry.target.c_str(), &st) == 0;
    if ((!entry.hadOld && errno != ENOENT) || (entry.hadOld && !S_ISREG(st.st_mode))) {
      error = "Could not access an existing shader cache.";
      return false;
    }
  }
  progress.phase = Phase::Installing;
  progress.current = 0;
  progress.total = entries.size();
  bool ok = true;
  for (auto &entry : entries) {
    if (cancel.load()) { ok = false; break; }
    if (entry.hadOld) {
      if (rename(entry.target.c_str(), entry.backup.c_str()) != 0) { ok = false; break; }
      entry.backedUp = true;
    }
    if (rename(entry.staged.c_str(), entry.target.c_str()) != 0) { ok = false; break; }
    entry.installed = true;
    ++progress.current;
  }
  if (ok && fsdevCommitDevice("sdmc") != 0) ok = false;
  if (!ok) {
    bool restored = true;
    for (auto it = entries.rbegin(); it != entries.rend(); ++it) {
      if (it->installed) remove(it->target.c_str());
      if (it->backedUp && rename(it->backup.c_str(), it->target.c_str()) != 0) {
        staging.Keep(it->backup);
        restored = false;
      }
    }
    if (!cancel.load()) error = "Could not install the shader pack. Check the free space on your SD card.";
    if (!restored) error = "Could not restore a previous cache. Its backup was kept in the download folder.";
  }
  fsdevCommitDevice("sdmc");
  return ok;
}

struct CatalogReader : rapidjson::BaseReaderHandler<rapidjson::UTF8<>, CatalogReader> {
  std::vector<Pack> packs;
  std::set<std::string> titles;
  Pack current;
  std::string field;
  unsigned depth = 0;
  bool hasName = false, hasRegion = false;

  bool Default() { return depth >= 2 && (depth != 2 || (field != "name" && field != "region")); }
  bool StartObject() {
    if (depth == 1) { hasName = hasRegion = false; field.clear(); }
    else if (depth && !Default()) return false;
    return ++depth <= 32;
  }
  bool EndObject(rapidjson::SizeType) {
    if (depth == 2) {
      if (!hasName || !hasRegion) return false;
      packs.push_back(std::move(current));
      current = {};
    }
    return depth-- > 0;
  }
  bool StartArray() {
    if (!Default()) return false;
    return ++depth <= 32;
  }
  bool EndArray(rapidjson::SizeType) { return depth-- > 2; }
  bool Key(const char *text, rapidjson::SizeType length, bool) {
    if (depth == 1) {
      uint64_t title = 0;
      current.titleId.assign(text, length);
      return titles.size() < 10000 && TitleId(current.titleId, title) && titles.insert(current.titleId).second;
    }
    if (depth == 2) field.assign(text, length);
    return true;
  }
  bool String(const char *text, rapidjson::SizeType length, bool) {
    if (depth != 2 || (field != "name" && field != "region")) return Default();
    const bool name = field == "name";
    bool &present = name ? hasName : hasRegion;
    if (present || (name && !length) || length > (name ? 256u : 32u) ||
        std::any_of(text, text + length, [](unsigned char c) { return c < 32; })) return false;
    (name ? current.name : current.region).assign(text, length);
    present = true;
    return true;
  }
};

}

void RemoveLeftovers(const std::string &cacheDir) {
  std::vector<FolderEntry> entries;
  ListFolder(cacheDir, entries);
  for (const auto &entry : entries)
    if (entry.name.compare(0, 17, ".shader-download-") == 0) RemoveTree(cacheDir + "/" + entry.name);
}

bool LoadCatalog(std::vector<Pack> &packs, std::string &error, const std::atomic_bool &cancel) {
  std::string body;
  Transfer transfer;
  transfer.body = &body;
  transfer.limit = 4 * 1024 * 1024;
  transfer.cancel = &cancel;
  if (!Download(std::string(repository) + "catalog.json", transfer, error)) return false;
  rapidjson::MemoryStream input(body.data(), body.size());
  rapidjson::Reader reader;
  CatalogReader catalog;
  if (!reader.Parse<rapidjson::kParseValidateEncodingFlag | rapidjson::kParseIterativeFlag>(input, catalog)) {
    error = "Could not read the shader-pack catalog.";
    return false;
  }
  auto &found = catalog.packs;
  std::sort(found.begin(), found.end(), [](const Pack &a, const Pack &b) {
    return a.name != b.name ? a.name < b.name : a.region < b.region;
  });
  if (found.empty()) { error = "No shader packs are available."; return false; }
  if (cancel.load()) return false;
  packs = std::move(found);
  return true;
}

bool IsInstalled(const std::string &cacheDir, const Pack &pack, Type type) {
  uint64_t title = 0;
  if (!TitleId(pack.titleId, title)) return false;
  const auto path = cacheDir + "/shaderCache/transferable/" + pack.titleId;
  if (!ValidCache(path + "_shaders.bin", title, false)) return false;
  if (type == Type::Deko)
    return ValidFileCache(cacheDir + "/" NATIVE_CACHE_DIRECTORY + pack.titleId + NATIVE_CACHE_FILE, NATIVE_CACHE_VERSION, NATIVE_CACHE_VERSION);
  return ValidCache(path + "_vkpipeline.bin", title, true);
}

bool Install(const std::string &cacheDir, const Pack *pack, Progress &progress,
             const std::atomic_bool &cancel, std::string &error, Type type) {
  Staging staging;
  if (!staging.Create(cacheDir)) {
    error = "Could not create the shader download folder: " + cacheDir + " (" + std::strerror(errno) + ")";
    return false;
  }
  std::vector<Entry> entries;
  if (pack && type == Type::Transferable) {
    uint64_t title = 0;
    if (!TitleId(pack->titleId, title)) { error = "Invalid shader-pack title."; return false; }
    for (bool pipeline : {false, true}) {
      Entry entry;
      const auto filename = pack->titleId + (pipeline ? "_vkpipeline.bin" : "_shaders.bin");
      entry.name = "shaderCache/transferable/" + filename;
      entry.title = title;
      entry.pipeline = pipeline;
      entry.staged = staging.Path(filename);
      const auto url = std::string(transferableRepository) + (pipeline ? "pipelines/" : "shaders/") + filename;
      if (!DownloadFile(url, entry.staged, maxCache, 1, progress, cancel, error)) return false;
      if (!ValidCache(entry.staged, title, pipeline)) { error = "The downloaded shader cache is invalid."; return false; }
      entries.push_back(std::move(entry));
    }
  } else {
    const auto path = staging.Path("shaders.zip");
    uint64_t title = 0;
    if (pack && !TitleId(pack->titleId, title)) { error = "Invalid shader-pack title."; return false; }
    const auto url = type == Type::Transferable ? std::string(fullArchive) :
      pack ? std::string(repository) + NATIVE_PACK_DIRECTORY + pack->titleId + ".zip" :
      std::string(nativeArchives) + NATIVE_FULL_PACK;
    if (!DownloadFile(url, path, maxArchive, 4, progress, cancel, error)) return false;
    if (!ExtractArchive(path, staging, entries, progress, cancel, error, type, title)) {
      if (error.empty() && !cancel.load()) error = "Could not extract the shader pack.";
      return false;
    }
  }
  return InstallEntries(cacheDir, staging, entries, progress, cancel, error);
}

}
