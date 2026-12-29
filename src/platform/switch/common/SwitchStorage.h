#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace SwitchStorage
{
struct SmbShare
{
	std::string id;
	std::string name;
	std::string server;
	std::string share;
	std::string path;
	std::string user;
	std::string password;
	std::string domain;
	bool autoMount = true;
};

struct Location
{
	// Stable across umsN: renumbering.  Serial + VID/PID + LUN/partition are
	// preferred; model/capacity are used only when a bridge exposes no serial.
	std::string id;
	std::string path;
	std::string label;
	std::string physicalId;
};

struct UsbSnapshot
{
	std::uint64_t generation{};
	std::vector<Location> locations;
};

using UsbStatusCallback = void (*)(void* userData);

bool InitializeUsb(std::string* error = nullptr);
uint64_t UsbStatusGeneration();
void SetUsbStatusCallback(UsbStatusCallback callback, void* userData = nullptr);
UsbSnapshot GetUsbSnapshot();
std::string ResolveUsbPath(const std::string& id);
// A drive of the Switch 2 can't be ejected: it can be unplugged as soon as nothing is written to it.
#ifdef __SWITCH2__
inline constexpr bool CanEjectUsb = false;
#else
inline constexpr bool CanEjectUsb = true;
#endif
bool SafelyEjectUsb(const std::string& id, std::string* error = nullptr);
bool MountSmb(const SmbShare& share, std::string* error = nullptr,
              const std::atomic_bool* cancel = nullptr);
bool UnmountSmb(const std::string& id);
bool IsSmbMounted(const std::string& id);

std::string SmbRootPath(const std::string& id);
std::string SmbBrowsePath(const SmbShare& share);
std::vector<Location> ListUsbLocations();
std::vector<SmbShare> LoadSmbShares(const std::string& iniPath);
void InitializeFromConfig(const std::string& iniPath, bool initializeUsb = true,
                          std::vector<std::string>* errors = nullptr,
                          const std::string& requiredPath = {});
void Shutdown();
} // namespace SwitchStorage
