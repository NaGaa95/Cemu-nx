/* SPDX-License-Identifier: GPL-3.0-or-later */

#include "lsfg-vk-backend/lsfgvk.hpp"
#include "extraction/dll_reader.hpp"
#include "extraction/shader_registry.hpp"
#include "helpers/limits.hpp"
#include "helpers/utils.hpp"
#include "lsfg-vk-common/helpers/errors.hpp"
#include "lsfg-vk-common/helpers/pointers.hpp"
#include "lsfg-vk-common/vulkan/buffer.hpp"
#include "lsfg-vk-common/vulkan/command_buffer.hpp"
#include "lsfg-vk-common/vulkan/fence.hpp"
#include "lsfg-vk-common/vulkan/image.hpp"
#include "lsfg-vk-common/vulkan/timeline_semaphore.hpp"
#include "lsfg-vk-common/vulkan/vulkan.hpp"
#include "shaderchains/alpha0.hpp"
#include "shaderchains/alpha1.hpp"
#include "shaderchains/beta0.hpp"
#include "shaderchains/beta1.hpp"
#include "shaderchains/chain.hpp"
#include "shaderchains/delta0.hpp"
#include "shaderchains/delta1.hpp"
#include "shaderchains/gamma0.hpp"
#include "shaderchains/gamma1.hpp"
#include "shaderchains/generate.hpp"
#include "shaderchains/lsfg4.hpp"
#include "shaderchains/mipmaps.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <vulkan/vulkan_core.h>

#ifdef LSFGVK_TESTING_RENDERDOC
#include <renderdoc_app.h>
#include <dlfcn.h>
#endif

using namespace lsfgvk;
using namespace lsfgvk::backend;

namespace lsfgvk::backend {
    error::error(const std::string& msg, const std::exception& inner)
        : std::runtime_error(msg + "\n- " + inner.what()) {}
    error::error(const std::string& msg)
        : std::runtime_error(msg) {}
    error::~error() = default;

    /// instance class
    class InstanceImpl {
    public:
        /// create an instance
        /// (see lsfg-vk documentation)
        InstanceImpl(vk::PhysicalDeviceSelector selectPhysicalDevice,
            const std::filesystem::path& shaderDllPath,
            bool allowLowPrecision);

        /// create on an application-owned Vulkan device
        InstanceImpl(const BorrowedDevice& device,
            const std::filesystem::path& shaderDllPath,
            bool allowLowPrecision, bool allowLsfg4);

        /// get the Vulkan instance
        /// @return the Vulkan instance
        [[nodiscard]] const auto& getVulkan() const { return this->vk; }
        /// get the shader registry
        /// @return the shader registry of LSFG 3.1, unless LSFG 4 is used
        [[nodiscard]] const auto& getShaderRegistry() const { return *this->shaders; }
        /// get the shaders of LSFG 4
        /// @return the shaders, or nullptr if LSFG 3.1 is used
        [[nodiscard]] const Lsfg4Shaders* getLsfg4Shaders() const {
            return this->lsfg4Shaders ? &*this->lsfg4Shaders : nullptr;
        }
#ifdef LSFGVK_TESTING_RENDERDOC
        /// get the RenderDoc API
        /// @return the RenderDoc API
        [[nodiscard]] const auto& getRenderDocAPI() const { return this->renderdoc; }
#endif
        // Movable, non-copyable, custom destructor
        InstanceImpl(const InstanceImpl&) = delete;
        InstanceImpl& operator=(const InstanceImpl&) = delete;
        InstanceImpl(InstanceImpl&&) = default;
        InstanceImpl& operator=(InstanceImpl&&) = default;
        ~InstanceImpl();
    private:
        void loadShaders(const std::filesystem::path& shaderDllPath, bool allowLowPrecision, bool allowLsfg4);

        vk::Vulkan vk;
        std::optional<ShaderRegistry> shaders;
        std::optional<Lsfg4Shaders> lsfg4Shaders;

#ifdef LSFGVK_TESTING_RENDERDOC
        std::optional<RENDERDOC_API_1_6_0> renderdoc;
#endif
    };

    /// LSFG 3.1
    class Lsfg3 final : public Chain {
    public:
        /// create the images and passes
        /// @param ctx context data
        /// @param sourceImages pair of source images
        /// @param destImages the generated images
        /// @param images every image that has to be brought into the general layout
        Lsfg3(Ctx ctx, const std::pair<vk::Image, vk::Image>& sourceImages,
            const std::vector<vk::Image>& destImages, std::vector<VkImage>& images);

        /// clear the black image, once it is in the general layout
        void clear(const vk::CommandBuffer& cmd) const;

        void recordShared(const vk::CommandBuffer& cmd, size_t idx) override;
        void recordGenerated(const vk::CommandBuffer& cmd, size_t idx, size_t image) override;
        void setTimestamp(const vk::CommandBuffer& cmd, size_t image, float timestamp) override;
    private:
        vk::Image blackImage;
        Ctx ctx;

        Mipmaps mipmaps;
        std::array<Alpha0, 7> alpha0;
        std::array<Alpha1, 7> alpha1;
        Beta0 beta0;
        Beta1 beta1;
        struct Pass {
            std::vector<Gamma0> gamma0;
            std::vector<Gamma1> gamma1;

            std::vector<Delta0> delta0;
            std::vector<Delta1> delta1;
            ls::lazy<Generate> generate;
        };
        std::vector<Pass> passes;
        std::vector<float> cachedTimestamps;
        std::vector<vk::Barrier> scratchBarriers;
    };

    /// context class
    class ContextImpl {
    public:
        /// create a context
        /// (see lsfg-vk documentation)
        ContextImpl(const InstanceImpl& instance,
            std::pair<int, int> sourceFds, const std::vector<int>& destFds, int syncFd,
            VkExtent2D extent, bool hdr, float flow, bool perf);

        /// create a context with local, same-device resources
        ContextImpl(const InstanceImpl& instance,
            VkExtent2D extent, bool hdr, float flow, bool perf, size_t generatedFrameCount,
            uint32_t transferQueueFamilyIndex);

        /// schedule frames
        /// (see lsfg-vk documentation)
        void scheduleFrames();
        void recordFrame(const vk::CommandBuffer& cmdbuf);
        void recordFrame(const vk::CommandBuffer& cmdbuf, const float* timestamps, size_t count);

        [[nodiscard]] VkImage sourceImage(size_t index) const {
            return index ? this->sourceImages.second.handle() : this->sourceImages.first.handle();
        }
        [[nodiscard]] VkImage destinationImage(size_t index) const {
            return this->destImages.at(index).handle();
        }
        [[nodiscard]] VkSemaphore syncHandle() const { return this->syncSemaphore.handle(); }
        [[nodiscard]] uint64_t nextSourceValue() const { return this->idx; }
        [[nodiscard]] uint64_t generatedValue(size_t index) const {
            if (index >= this->destImages.size())
                throw std::out_of_range("generated frame index out of range");
            return this->idx + index + 1;
        }
    private:
        ContextImpl(const InstanceImpl& instance,
            std::pair<vk::Image, vk::Image> sourceImages,
            std::vector<vk::Image> destImages,
            vk::TimelineSemaphore syncSemaphore,
            VkExtent2D extent, bool hdr, float flow, bool perf);

        std::pair<vk::Image, vk::Image> sourceImages;
        std::vector<vk::Image> destImages;

        vk::TimelineSemaphore syncSemaphore; // imported
        vk::TimelineSemaphore prepassSemaphore;
        size_t idx{1};
        size_t fidx{0}; // real frame index

        std::vector<vk::CommandBuffer> cmdbufs;
        vk::Fence cmdbufFence;

        ls::R<const vk::Vulkan> vk;
        std::unique_ptr<Chain> chain;
    };
}

Instance::Instance(
        const DevicePicker& devicePicker,
        const std::filesystem::path& shaderDllPath,
        bool allowLowPrecision) {
    const auto selectFunc = [&devicePicker](const vk::VulkanInstanceFuncs funcs,
            const std::vector<VkPhysicalDevice>& devices) {
        for (const auto& device : devices) {
            // check if the physical device supports VK_EXT_pci_bus_info
            uint32_t ext_count{};
            funcs.EnumerateDeviceExtensionProperties(device, nullptr, &ext_count, VK_NULL_HANDLE);

            std::vector<VkExtensionProperties> extensions(ext_count);
            funcs.EnumerateDeviceExtensionProperties(device, nullptr, &ext_count, extensions.data());

            const bool has_pci_ext = std::ranges::find_if(extensions,
                [](const VkExtensionProperties& ext) {
                    return std::string(std::to_array(ext.extensionName).data())
                        == VK_EXT_PCI_BUS_INFO_EXTENSION_NAME;
                }) != extensions.end();

            // then fetch all available properties
            VkPhysicalDevicePCIBusInfoPropertiesEXT pciInfo{
                .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PCI_BUS_INFO_PROPERTIES_EXT
            };
            VkPhysicalDeviceProperties2 props{
                .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
                .pNext = has_pci_ext ? &pciInfo : nullptr
            };
            funcs.GetPhysicalDeviceProperties2(device, &props);

            std::array<char, 256> devname = std::to_array(props.properties.deviceName);
            devname.at(255) = '\0'; // ensure null-termination

            if (devicePicker(
                std::string(devname.data()),
                { backend::to_hex_id(props.properties.vendorID),
                  backend::to_hex_id(props.properties.deviceID) },
                has_pci_ext ? std::optional<std::string>{
                    std::to_string(pciInfo.pciBus) + ":" +
                    std::to_string(pciInfo.pciDevice) + "." +
                    std::to_string(pciInfo.pciFunction)
                } : std::nullopt
            ))
                return device;
        }

        throw ls::vulkan_error("no suitable physical device found");
    };

    this->m_impl = std::make_unique<InstanceImpl>(
        selectFunc, shaderDllPath, allowLowPrecision
    );
}

Instance::Instance(
        const BorrowedDevice& device,
        const std::filesystem::path& shaderDllPath,
        bool allowLowPrecision, bool allowLsfg4) {
    this->m_impl = std::make_unique<InstanceImpl>(
        device, shaderDllPath, allowLowPrecision, allowLsfg4
    );
}

bool Instance::usesLsfg4() const {
    return this->m_impl->getLsfg4Shaders() != nullptr;
}

namespace {
    /// find the cache file path
    std::filesystem::path findCacheFilePath() {
        const char* xdgCacheHome = std::getenv("XDG_CACHE_HOME");
        if (xdgCacheHome && *xdgCacheHome != '\0')
            return std::filesystem::path(xdgCacheHome) / "lsfg-vk_pipeline_cache.bin";

        const char* home = std::getenv("HOME");
        if (home && *home != '\0')
            return std::filesystem::path(home) / ".cache" / "lsfg-vk_pipeline_cache.bin";

        return{"/tmp/lsfg-vk_pipeline_cache.bin"};
    }
    /// create a Vulkan instance
    vk::Vulkan createVulkanInstance(vk::PhysicalDeviceSelector selectPhysicalDevice) {
        try {
            return{
                "lsfg-vk", vk::version{2, 0, 0},
                "lsfg-vk-engine", vk::version{2, 0, 0},
                selectPhysicalDevice,
                false, std::nullopt,
                findCacheFilePath()
            };
        } catch (const std::exception& e) {
            throw backend::error("Unable to initialize Vulkan", e);
        }
    }

    /// wrap Vulkan handles owned by the embedding application
    vk::Vulkan createBorrowedVulkan(const BorrowedDevice& device) {
        if (!device.instance || !device.physicalDevice || !device.device ||
                !device.queue || !device.getInstanceProcAddr)
            throw backend::error("Incomplete borrowed Vulkan device");

        try {
            auto instanceFuncs = vk::initVulkanInstanceFuncs(
                device.instance, device.getInstanceProcAddr, false);
            auto deviceFuncs = vk::initVulkanDeviceFuncs(
                instanceFuncs, device.device, true);
            return {
                device.instance, device.device, device.physicalDevice,
                device.queueFamilyIndex, device.queue, device.fp16,
                instanceFuncs, deviceFuncs,
                std::nullopt, device.pipelineCachePath
            };
        } catch (const std::exception& e) {
            throw backend::error("Unable to borrow Vulkan device", e);
        }
    }
#ifdef LSFGVK_TESTING_RENDERDOC
    /// load RenderDoc integration
    std::optional<RENDERDOC_API_1_6_0> loadRenderDocIntegration() {
        void* module = dlopen("librenderdoc.so", RTLD_NOW | RTLD_NOLOAD);
        if (!module)
            return std::nullopt;

        auto renderdocGetAPI = reinterpret_cast<pRENDERDOC_GetAPI>(
            dlsym(module, "RENDERDOC_GetAPI"));
        if (!renderdocGetAPI)
            return std::nullopt;

        RENDERDOC_API_1_6_0* api{};
        renderdocGetAPI(eRENDERDOC_API_Version_1_6_0, reinterpret_cast<void**>(&api));
        if (!api)
            return std::nullopt;

        return *api;
    }
#endif
}

InstanceImpl::InstanceImpl(vk::PhysicalDeviceSelector selectPhysicalDevice,
            const std::filesystem::path& shaderDllPath,
            bool allowLowPrecision)
        : vk(createVulkanInstance(selectPhysicalDevice)) {
    this->loadShaders(shaderDllPath, allowLowPrecision, false);
#ifdef LSFGVK_TESTING_RENDERDOC
    this->renderdoc = loadRenderDocIntegration();
#endif
}

InstanceImpl::InstanceImpl(const BorrowedDevice& device,
            const std::filesystem::path& shaderDllPath,
            bool allowLowPrecision, bool allowLsfg4)
        : vk(createBorrowedVulkan(device)) {
    this->loadShaders(shaderDllPath, allowLowPrecision, allowLsfg4);
}

void InstanceImpl::loadShaders(const std::filesystem::path& shaderDllPath,
        bool allowLowPrecision, bool allowLsfg4) {
    std::unordered_map<uint32_t, std::vector<uint8_t>> resources{};
    try {
        resources = backend::extractResourcesFromDLL(shaderDllPath);
    } catch (const std::exception& e) {
        throw backend::error("Unable to parse Lossless Scaling DLL", e);
    }

    try {
        if (allowLsfg4 && backend::hasLsfg4(resources))
            this->lsfg4Shaders.emplace(backend::buildLsfg4Shaders(this->vk, resources));
        else
            this->shaders.emplace(backend::buildShaderRegistry(
                this->vk, allowLowPrecision && this->vk.supportsFP16(), resources));
    } catch (const std::exception& e) {
        throw backend::error("Unable to build shader registry", e);
    }
}

Context& Instance::openContext(std::pair<int, int> sourceFds, const std::vector<int>& destFds,
        int syncFd, uint32_t width, uint32_t height,
        bool hdr, float flow, bool perf) {
    const VkExtent2D extent{ width, height };
    Context& context = *this->m_contexts.emplace_back(std::make_unique<ContextImpl>(*this->m_impl,
        sourceFds, destFds, syncFd,
        extent, hdr, flow, perf
    ));

    // Context construction creates the compute pipelines. Persisting earlier,
    // in InstanceImpl's constructor, only saved an empty pipeline cache.
    this->m_impl->getVulkan().persistPipelineCache();
    return context;
}

Context& Instance::openLocalContext(uint32_t width, uint32_t height,
        bool hdr, float flow, bool perf, size_t generatedFrameCount,
        uint32_t transferQueueFamilyIndex) {
    if (!generatedFrameCount)
        throw backend::error("At least one generated frame is required");

    const VkExtent2D extent{ width, height };
    Context& context = *this->m_contexts.emplace_back(std::make_unique<ContextImpl>(*this->m_impl,
        extent, hdr, flow, perf, generatedFrameCount, transferQueueFamilyIndex
    ));

    // Save the cache only after every local LSFG pipeline has been created.
    this->m_impl->getVulkan().persistPipelineCache();
    return context;
}

namespace {
    /// import source images
    std::pair<vk::Image, vk::Image> importImages(const vk::Vulkan& vk,
            const std::pair<int, int>& sourceFds,
            VkExtent2D extent, VkFormat format) {
        try {
            return {
                vk::Image(vk, extent, format,
                    VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, sourceFds.first),
                vk::Image(vk, extent, format,
                    VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, sourceFds.second)
            };
        } catch (const std::exception& e) {
            throw backend::error("Unable to import destination images", e);
        }
    }
    /// import destination images
    std::vector<vk::Image> importImages(const vk::Vulkan& vk,
            const std::vector<int>& destFds,
            VkExtent2D extent, VkFormat format) {
        try {
            std::vector<vk::Image> destImages;
            destImages.reserve(destFds.size());

            for (const auto& fd : destFds)
                destImages.emplace_back(vk, extent, format,
                    VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, fd);

            return destImages;
        } catch (const std::exception& e) {
            throw backend::error("Unable to import destination images", e);
        }
    }
    /// create source images on the borrowed device
    std::pair<vk::Image, vk::Image> createLocalSourceImages(const vk::Vulkan& vk,
            VkExtent2D extent, VkFormat format, uint32_t transferQueueFamilyIndex) {
        try {
            std::vector<uint32_t> queueFamilies{vk.queuefamily()};
            if (transferQueueFamilyIndex != VK_QUEUE_FAMILY_IGNORED &&
                    transferQueueFamilyIndex != vk.queuefamily())
                queueFamilies.push_back(transferQueueFamilyIndex);
            const VkImageUsageFlags usage = VK_IMAGE_USAGE_STORAGE_BIT |
                VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                VK_IMAGE_USAGE_TRANSFER_DST_BIT;
            return {
                vk::Image(vk, extent, format, usage,
                    std::nullopt, std::nullopt, queueFamilies),
                vk::Image(vk, extent, format, usage,
                    std::nullopt, std::nullopt, queueFamilies)
            };
        } catch (const std::exception& e) {
            throw backend::error("Unable to create local source images", e);
        }
    }
    /// create generated-frame images on the borrowed device
    std::vector<vk::Image> createLocalDestinationImages(const vk::Vulkan& vk,
            size_t count, VkExtent2D extent, VkFormat format,
            uint32_t transferQueueFamilyIndex) {
        try {
            std::vector<uint32_t> queueFamilies{vk.queuefamily()};
            if (transferQueueFamilyIndex != VK_QUEUE_FAMILY_IGNORED &&
                    transferQueueFamilyIndex != vk.queuefamily())
                queueFamilies.push_back(transferQueueFamilyIndex);
            std::vector<vk::Image> images;
            images.reserve(count);
            const VkImageUsageFlags usage = VK_IMAGE_USAGE_STORAGE_BIT |
                VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
            for (size_t i = 0; i < count; ++i)
                images.emplace_back(vk, extent, format, usage,
                    std::nullopt, std::nullopt, queueFamilies);
            return images;
        } catch (const std::exception& e) {
            throw backend::error("Unable to create local destination images", e);
        }
    }
    /// create a black image
    vk::Image createBlackImage(const vk::Vulkan& vk) {
        try {
            return{vk,
                { .width = 4, .height = 4 },
                VK_FORMAT_R8G8B8A8_UNORM,
                VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                    VK_IMAGE_USAGE_TRANSFER_DST_BIT
            };
        } catch (const std::exception& e) {
            throw backend::error("Unable to create black image", e);
        }
    }
    /// import timeline semaphore
    vk::TimelineSemaphore importTimelineSemaphore(const vk::Vulkan& vk, int syncFd) {
        try {
            return{vk, 0, syncFd};
        } catch (const std::exception& e) {
            throw backend::error("Unable to import timeline semaphore", e);
        }
    }
    /// create the in-process synchronization semaphore
    vk::TimelineSemaphore createLocalTimelineSemaphore(const vk::Vulkan& vk) {
        try {
            return {vk, 0};
        } catch (const std::exception& e) {
            throw backend::error("Unable to create local timeline semaphore", e);
        }
    }
    /// create prepass semaphores
    vk::TimelineSemaphore createPrepassSemaphore(const vk::Vulkan& vk) {
        try {
            return{vk, 0};
        } catch (const std::exception& e) {
            throw backend::error("Unable to create prepass semaphore", e);
        }
    }
    /// create command buffers
    std::vector<vk::CommandBuffer> createCommandBuffers(const vk::Vulkan& vk, size_t count) {
        try {
            std::vector<vk::CommandBuffer> cmdbufs;
            cmdbufs.reserve(count);

            for (size_t i = 0; i < count; ++i)
                cmdbufs.emplace_back(vk);

            return cmdbufs;
        } catch (const std::exception& e) {
            throw backend::error("Unable to create command buffers", e);
        }
    }
    /// create context data
    Ctx createCtx(const InstanceImpl& instance, VkExtent2D extent,
            bool hdr, float flow, bool perf, size_t count) {
        const auto& vk = instance.getVulkan();
        const auto& shaders = instance.getShaderRegistry();

        try {
            std::vector<vk::Buffer> constantBuffers{};
            constantBuffers.reserve(count);

            for (size_t i = 0; i < count; ++i)
                constantBuffers.emplace_back(vk,
                    backend::getDefaultConstantBuffer(
                        i, count, flow
                    ),
                    VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT
                );

            return {
                .vk = std::ref(vk),
                .shaders = std::ref(shaders),
                .pool{vk, backend::calculateDescriptorPoolLimits(count, perf)},
                .constantBuffer{vk, backend::getDefaultConstantBuffer(0, 1, flow)},
                .constantBuffers{std::move(constantBuffers)},
                .bnbSampler{vk, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER, VK_COMPARE_OP_NEVER, false},
                .bnwSampler{vk, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER, VK_COMPARE_OP_NEVER, true},
                .eabSampler{vk, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_COMPARE_OP_ALWAYS, false},
                .sourceExtent = extent,
                .flowExtent = VkExtent2D {
                    .width = static_cast<uint32_t>(static_cast<float>(extent.width) / flow),
                    .height = static_cast<uint32_t>(static_cast<float>(extent.height) / flow)
                },
                .hdr = hdr,
                .flow = flow,
                .perf = perf,
                .count = count
            };
        } catch (const std::exception& e) {
            throw backend::error("Unable to create context", e);
        }
    }
}

ContextImpl::ContextImpl(const InstanceImpl& instance,
            std::pair<int, int> sourceFds, const std::vector<int>& destFds, int syncFd,
            VkExtent2D extent, bool hdr, float flow, bool perf) : ContextImpl(
        instance,
        importImages(instance.getVulkan(), sourceFds,
            extent, hdr ? VK_FORMAT_R16G16B16A16_SFLOAT : VK_FORMAT_R8G8B8A8_UNORM),
        importImages(instance.getVulkan(), destFds,
            extent, hdr ? VK_FORMAT_R16G16B16A16_SFLOAT : VK_FORMAT_R8G8B8A8_UNORM),
        importTimelineSemaphore(instance.getVulkan(), syncFd),
        extent, hdr, flow, perf) {
}

ContextImpl::ContextImpl(const InstanceImpl& instance,
            VkExtent2D extent, bool hdr, float flow, bool perf,
            size_t generatedFrameCount, uint32_t transferQueueFamilyIndex) : ContextImpl(
        instance,
        createLocalSourceImages(instance.getVulkan(), extent,
            hdr ? VK_FORMAT_R16G16B16A16_SFLOAT : VK_FORMAT_R8G8B8A8_UNORM,
            transferQueueFamilyIndex),
        createLocalDestinationImages(instance.getVulkan(), generatedFrameCount, extent,
            hdr ? VK_FORMAT_R16G16B16A16_SFLOAT : VK_FORMAT_R8G8B8A8_UNORM,
            transferQueueFamilyIndex),
        createLocalTimelineSemaphore(instance.getVulkan()),
        extent, hdr, flow, perf) {
}

Lsfg3::Lsfg3(Ctx ctxArg, const std::pair<vk::Image, vk::Image>& sourceImages,
            const std::vector<vk::Image>& destImages, std::vector<VkImage>& images) :
        blackImage(createBlackImage(ctxArg.vk)),
        ctx(std::move(ctxArg)),
        mipmaps(ctx, sourceImages),
        alpha0{
            Alpha0(ctx, mipmaps.getImages().at(0)),
            Alpha0(ctx, mipmaps.getImages().at(1)),
            Alpha0(ctx, mipmaps.getImages().at(2)),
            Alpha0(ctx, mipmaps.getImages().at(3)),
            Alpha0(ctx, mipmaps.getImages().at(4)),
            Alpha0(ctx, mipmaps.getImages().at(5)),
            Alpha0(ctx, mipmaps.getImages().at(6))
        },
        alpha1{
            Alpha1(ctx, 3, alpha0.at(0).getImages()),
            Alpha1(ctx, 2, alpha0.at(1).getImages()),
            Alpha1(ctx, 2, alpha0.at(2).getImages()),
            Alpha1(ctx, 2, alpha0.at(3).getImages()),
            Alpha1(ctx, 2, alpha0.at(4).getImages()),
            Alpha1(ctx, 2, alpha0.at(5).getImages()),
            Alpha1(ctx, 2, alpha0.at(6).getImages())
        },
        beta0(ctx, alpha1.at(0).getImages()),
        beta1(ctx, beta0.getImages()) {
    // build main passes
    for (size_t i = 0; i < destImages.size(); ++i) {
        auto& pass = this->passes.emplace_back();

        pass.gamma0.reserve(7);
        pass.gamma1.reserve(7);
        pass.delta0.reserve(3);
        pass.delta1.reserve(3);
        for (size_t j = 0; j < 7; j++) {
            if (j == 0) { // first pass has no prior data
                pass.gamma0.emplace_back(ctx, i,
                    this->alpha1.at(6 - j).getImages(),
                    this->blackImage
                );
                pass.gamma1.emplace_back(ctx, i,
                    pass.gamma0.at(j).getImages(),
                    this->blackImage,
                    this->beta1.getImages().at(5)
                );
            } else { // other passes use prior data
                pass.gamma0.emplace_back(ctx, i,
                    this->alpha1.at(6 - j).getImages(),
                    pass.gamma1.at(j - 1).getImage()
                );
                pass.gamma1.emplace_back(ctx, i,
                    pass.gamma0.at(j).getImages(),
                    pass.gamma1.at(j - 1).getImage(),
                    this->beta1.getImages().at(6 - j)
                );
            }

            if (j == 4) { // first special pass has no prior data
                pass.delta0.emplace_back(ctx, i,
                    this->alpha1.at(6 - j).getImages(),
                    this->blackImage,
                    pass.gamma1.at(j - 1).getImage()
                );
                pass.delta1.emplace_back(ctx, i,
                    pass.delta0.at(j - 4).getImages0(),
                    pass.delta0.at(j - 4).getImages1(),
                    this->blackImage,
                    this->beta1.getImages().at(6 - j),
                    this->blackImage
                );
            } else if (j > 4) { // further passes do
                pass.delta0.emplace_back(ctx, i,
                    this->alpha1.at(6 - j).getImages(),
                    pass.delta1.at(j - 5).getImage0(),
                    pass.gamma1.at(j - 1).getImage()
                );
                pass.delta1.emplace_back(ctx, i,
                    pass.delta0.at(j - 4).getImages0(),
                    pass.delta0.at(j - 4).getImages1(),
                    pass.delta1.at(j - 5).getImage0(),
                    this->beta1.getImages().at(6 - j),
                    pass.delta1.at(j - 5).getImage1()
                );
            }
        }

        pass.generate.emplace(ctx, i,
            sourceImages,
            pass.gamma1.at(6).getImage(),
            pass.delta1.at(2).getImage0(),
            pass.delta1.at(2).getImage1(),
            destImages.at(i)
        );
    }

    this->cachedTimestamps.reserve(destImages.size());
    for (size_t i = 0; i < destImages.size(); ++i)
        this->cachedTimestamps.push_back(
            backend::getDefaultConstantBuffer(i, destImages.size(), this->ctx.flow).timestamp);
    this->scratchBarriers.reserve(64);

    // collect all images
    images.push_back(this->blackImage.handle());
    mipmaps.prepare(images);
    for (size_t i = 0; i < 7; ++i) {
        alpha0.at(i).prepare(images);
        alpha1.at(i).prepare(images);
    }
    beta0.prepare(images);
    beta1.prepare(images);
    for (const auto& pass : this->passes) {
        for (size_t i = 0; i < 7; ++i) {
            pass.gamma0.at(i).prepare(images);
            pass.gamma1.at(i).prepare(images);

            if (i < 4) continue;
            pass.delta0.at(i - 4).prepare(images);
            pass.delta1.at(i - 4).prepare(images);
        }
    }
}

void Lsfg3::clear(const vk::CommandBuffer& cmdbuf) const {
    cmdbuf.clearColorImage(ctx.vk, this->blackImage, VkClearColorValue{});
    cmdbuf.insertBarriers(ctx.vk, {
        vk::Barrier{
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_SHADER_READ_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_GENERAL,
            .newLayout = VK_IMAGE_LAYOUT_GENERAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = this->blackImage.handle(),
            .subresourceRange = {
                .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                .levelCount = 1,
                .layerCount = 1
            }
        }
    });
}

ContextImpl::ContextImpl(const InstanceImpl& instance,
            std::pair<vk::Image, vk::Image> sourceImagesArg,
            std::vector<vk::Image> destImagesArg,
            vk::TimelineSemaphore syncSemaphoreArg,
            VkExtent2D extent, bool hdr, float flow, bool perf) :
        sourceImages(std::move(sourceImagesArg)),
        destImages(std::move(destImagesArg)),
        syncSemaphore(std::move(syncSemaphoreArg)),
        prepassSemaphore(createPrepassSemaphore(instance.getVulkan())),
        cmdbufs(createCommandBuffers(instance.getVulkan(), this->destImages.size() + 1)),
        cmdbufFence(instance.getVulkan()),
        vk(std::cref(instance.getVulkan())) {
    std::vector<VkImage> images{};
    for (const auto& image : this->destImages)
        images.push_back(image.handle());

    std::function<void(const vk::CommandBuffer&)> clear;
    if (const auto* shaders = instance.getLsfg4Shaders()) {
        auto lsfg4 = std::make_unique<Lsfg4>(this->vk, *shaders, this->sourceImages, this->destImages,
            extent, hdr, flow, perf, images);
        clear = [chain = lsfg4.get()](const vk::CommandBuffer& cmdbuf) { chain->clear(cmdbuf); };
        this->chain = std::move(lsfg4);
    } else {
        auto lsfg3 = std::make_unique<Lsfg3>(
            createCtx(instance, extent, hdr, flow, perf, this->destImages.size()),
            this->sourceImages, this->destImages, images);
        clear = [chain = lsfg3.get()](const vk::CommandBuffer& cmdbuf) { chain->clear(cmdbuf); };
        this->chain = std::move(lsfg3);
    }

    std::vector<vk::Barrier> barriers{};
    barriers.reserve(images.size());

    for (const auto& image : images) {
        barriers.emplace_back(vk::Barrier {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            .newLayout = VK_IMAGE_LAYOUT_GENERAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = image,
            .subresourceRange = {
                .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                .levelCount = 1,
                .layerCount = 1
            }
        });
    }

    const vk::CommandBuffer cmdbuf{this->vk};
    cmdbuf.begin(this->vk);
    cmdbuf.insertBarriers(this->vk, barriers);
    clear(cmdbuf);
    cmdbuf.end(this->vk);
    cmdbuf.submit(this->vk); // wait for completion
}

void Instance::scheduleFrames(Context& context) { // NOLINT (static)
#ifdef LSFGVK_TESTING_RENDERDOC
    const auto& impl = this->m_impl;
    if (impl->getRenderDocAPI()) {
        impl->getRenderDocAPI()->StartFrameCapture(
            RENDERDOC_DEVICEPOINTER_FROM_VKINSTANCE(impl->getVulkan().inst()),
            nullptr);
    }
#endif
    try {
        context.scheduleFrames();
    } catch (const std::exception& e) {
        throw backend::error("Unable to schedule frames", e);
    }
#ifdef LSFGVK_TESTING_RENDERDOC
    if (impl->getRenderDocAPI()) {
        impl->getVulkan().df().DeviceWaitIdle(impl->getVulkan().dev());
        impl->getRenderDocAPI()->EndFrameCapture(
            RENDERDOC_DEVICEPOINTER_FROM_VKINSTANCE(impl->getVulkan().inst()),
            nullptr);
    }
#endif
}

void Lsfg3::recordShared(const vk::CommandBuffer& cmdbuf, size_t idx) {
    this->mipmaps.render(ctx.vk, cmdbuf, idx);

    // Batched independent Alpha0 dispatches across all 7 pyramid levels (21 barriers -> 3 barriers).
    for (size_t step = 0; step < 3; ++step) {
        this->scratchBarriers.clear();
        for (size_t i = 0; i < 7; ++i)
            this->alpha0.at(6 - i).appendStepBarriers(step, this->scratchBarriers);
        cmdbuf.insertComputeBarriers(ctx.vk, this->scratchBarriers);
        VkPipeline lastPipeline = VK_NULL_HANDLE;
        for (size_t i = 0; i < 7; ++i)
            this->alpha0.at(6 - i).dispatchStepNoBarrier(ctx.vk, cmdbuf, step, lastPipeline);
    }

    // Batched independent Alpha1 dispatches across all 7 pyramid levels (7 barriers -> 1 barrier).
    this->scratchBarriers.clear();
    for (size_t i = 0; i < 7; ++i)
        this->alpha1.at(6 - i).appendBarriers(idx, this->scratchBarriers);
    cmdbuf.insertComputeBarriers(ctx.vk, this->scratchBarriers);
    {
        VkPipeline lastPipeline = VK_NULL_HANDLE;
        for (size_t i = 0; i < 7; ++i)
            this->alpha1.at(6 - i).dispatchNoBarrier(ctx.vk, cmdbuf, idx, lastPipeline);
    }

    this->beta0.render(ctx.vk, cmdbuf, idx);
    this->beta1.render(ctx.vk, cmdbuf);
}

void Lsfg3::recordGenerated(const vk::CommandBuffer& cmdbuf, size_t idx, size_t image) {
    const auto& pass = this->passes.at(image);
    for (size_t j = 0; j < 7; ++j) {
        pass.gamma0.at(j).render(ctx.vk, cmdbuf, idx);
        pass.gamma1.at(j).render(ctx.vk, cmdbuf);

        if (j < 4) continue;
        pass.delta0.at(j - 4).render(ctx.vk, cmdbuf, idx);
        pass.delta1.at(j - 4).render(ctx.vk, cmdbuf);
    }
    pass.generate->render(ctx.vk, cmdbuf, idx);
}

void Lsfg3::setTimestamp(const vk::CommandBuffer& cmdbuf, size_t image, float timestamp) {
    if (this->cachedTimestamps.at(image) == timestamp) return;
    auto cb = backend::getDefaultConstantBuffer(image, this->passes.size(), this->ctx.flow);
    cb.timestamp = timestamp;
    cmdbuf.updateBuffer(ctx.vk, this->ctx.constantBuffers.at(image), &cb, sizeof(cb));
    this->cachedTimestamps.at(image) = timestamp;
}

void Context::scheduleFrames() {
    // wait for previous pre-pass to complete
    if (this->fidx && !this->cmdbufFence.wait(this->vk))
        throw backend::error("Timeout waiting for previous frame to complete");
    this->cmdbufFence.reset(this->vk);

    // schedule pre-pass
    const auto& cmdbuf = this->cmdbufs.at(0);
    cmdbuf.begin(this->vk);
    this->chain->recordShared(cmdbuf, this->fidx);
    cmdbuf.end(this->vk);
    cmdbuf.submit(this->vk,
        {}, this->syncSemaphore.handle(), this->idx,
        {}, this->prepassSemaphore.handle(), this->idx
    );

    this->idx++;

    // schedule main passes
    for (size_t i = 0; i < this->destImages.size(); i++) {
        const auto& cmdbuf = this->cmdbufs.at(i + 1);
        cmdbuf.begin(this->vk);
        this->chain->recordGenerated(cmdbuf, this->fidx, i);
        cmdbuf.end(this->vk);
        cmdbuf.submit(this->vk,
            {}, this->prepassSemaphore.handle(), this->idx - 1,
            {}, this->syncSemaphore.handle(), this->idx + i,
            i == this->destImages.size() - 1 ? this->cmdbufFence.handle() : VK_NULL_HANDLE
        );
    }

    this->idx += this->destImages.size();
    this->fidx++;
}

void Context::recordFrame(const vk::CommandBuffer& cmdbuf) {
    this->recordFrame(cmdbuf, nullptr, this->destImages.size());
}

void Context::recordFrame(const vk::CommandBuffer& cmdbuf, const float* timestamps, size_t count) {
    const size_t activeCount = std::min(count, this->destImages.size());

    // Upload any changed dynamic timestamps in-stream on the GPU timeline (MAKO uploadChangedTimestamp).
    for (size_t i = 0; timestamps && i < activeCount; ++i)
        this->chain->setTimestamp(cmdbuf, i, std::clamp(timestamps[i], 0.05F, 0.95F));

    this->chain->recordShared(cmdbuf, this->fidx);
    for (size_t i = 0; i < activeCount; ++i)
        this->chain->recordGenerated(cmdbuf, this->fidx, i);

    // Preserve public timeline state if the context later uses scheduleFrames().
    this->idx += 1 + this->destImages.size();
    this->fidx++;
}

void Instance::recordFrame(Context& context, const vk::CommandBuffer& commandBuffer) {
    try {
        context.recordFrame(commandBuffer);
    } catch (const std::exception& e) {
        throw backend::error("Unable to record frame-generation passes", e);
    }
}

void Instance::recordFrame(Context& context, const vk::CommandBuffer& commandBuffer,
        const float* timestamps, size_t count) {
    try {
        context.recordFrame(commandBuffer, timestamps, count);
    } catch (const std::exception& e) {
        throw backend::error("Unable to record frame-generation passes", e);
    }
}

void Instance::closeContext(const Context& context) {
    auto it = std::ranges::find_if(this->m_contexts,
        [context = &context](const std::unique_ptr<ContextImpl>& ctx) {
            return ctx.get() == context;
        });
    if (it == this->m_contexts.end())
        throw backend::error("attempted to close unknown context",
            std::runtime_error("no such context"));

    const auto& vk = this->m_impl->getVulkan();
    vk.df().DeviceWaitIdle(vk.dev());

    this->m_contexts.erase(it);
}

const vk::Vulkan& Instance::vulkan() const {
    return this->m_impl->getVulkan();
}

VkImage Instance::sourceImage(const Context& context, size_t index) const {
    if (index >= 2)
        throw backend::error("source image index out of range");
    return context.sourceImage(index);
}

VkImage Instance::destinationImage(const Context& context, size_t index) const {
    return context.destinationImage(index);
}

VkSemaphore Instance::syncSemaphore(const Context& context) const {
    return context.syncHandle();
}

uint64_t Instance::nextSourceValue(const Context& context) const {
    return context.nextSourceValue();
}

uint64_t Instance::generatedValue(const Context& context, size_t index) const {
    return context.generatedValue(index);
}

Instance::~Instance() = default;

// leaking shenanigans

namespace {
    bool leaking{false}; // NOLINT (global variable)
}

InstanceImpl::~InstanceImpl() {
    if (!leaking) return;

    try {
        new vk::Vulkan(std::move(this->vk));
    } catch (...) {}

}

void backend::makeLeaking() {
    leaking = true;
}
