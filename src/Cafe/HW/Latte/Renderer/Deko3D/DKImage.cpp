#include "DKImage.h"
#include "DKCommandBufferManager.h"
#include "DKContext.h"
#include "DKMemoryTracker.h"
#include "util/ChunkedHeap/ChunkedHeap.h"

namespace Deko3D
{
	namespace
	{
		constexpr u32 IMAGE_BLOCK_FLAGS = DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image;
		constexpr u32 SHARED_BLOCK_SIZE = 8 * 1024 * 1024;
		constexpr u32 MAX_SHARED_IMAGE_SIZE = 1024 * 1024;
	} // namespace

	// Small images share memory blocks: one takes about ten calls into the GPU driver to make and free, and the driver
	// tracks them in memory of a fixed size. A block lives as long as an image in it.
	struct DKImage::SharedBlock
	{
		SharedBlock() : heap(nullptr, SHARED_BLOCK_SIZE)
		{
			memory = dk::MemBlockMaker{g_dk_context->GetDevice(), SHARED_BLOCK_SIZE}.setFlags(IMAGE_BLOCK_FLAGS).create();
			MemoryTracker::RegisterMemBlock(memory, "images");
		}
		~SharedBlock()
		{
			MemoryTracker::UnregisterMemBlock(memory);
		}
		dk::UniqueMemBlock memory;
		VHeap heap;
	};

	bool DKImage::AllocateShared(u32 size, u32 alignment)
	{
		static std::vector<std::weak_ptr<SharedBlock>> s_blocks;
		std::erase_if(s_blocks, [](const auto& block) { return block.expired(); });
		for (const auto& entry : s_blocks)
		{
			auto block = entry.lock();
			if (block->heap.allocOffset(size, alignment, m_offset))
			{
				m_sharedBlock = std::move(block);
				return true;
			}
		}
		auto block = std::make_shared<SharedBlock>();
		if (!block->memory || !block->heap.allocOffset(size, alignment, m_offset))
			return false;
		s_blocks.push_back(block);
		m_sharedBlock = std::move(block);
		return true;
	}

	std::unique_ptr<DKImage> DKImage::Create(u32 width, u32 height, DkImageFormat format, u32 flags,
											 DkImageType type, u32 depth, u32 mipLevels, bool zeroFill)
	{
		auto result = std::make_unique<DKImage>();
		auto maker = dk::ImageLayoutMaker{g_dk_context->GetDevice()}
			.setFlags(flags)
			.setType(type)
			.setFormat(format)
			.setDimensions(width, type == DkImageType_1DArray ? depth : height,
						   type == DkImageType_CubemapArray ? depth / 6 : depth)
			.setMipLevels(mipLevels);
		maker.initialize(result->m_layout);
		const u32 alignment = result->m_layout.getAlignment();
		const u64 size = AlignUp(result->m_layout.getSize(), std::max<u64>(alignment, DK_MEMBLOCK_ALIGNMENT));
		if (!size || size > std::numeric_limits<u32>::max())
			return nullptr;
		// (not for compressed images, which are remapped in big pages, and depth buffers, whose culling data goes by address)
		const bool isDepth = format >= DkImageFormat_S8 && format <= DkImageFormat_ZF32_X24S8;
		const bool shared = !zeroFill && !isDepth && size <= MAX_SHARED_IMAGE_SIZE && alignment <= DK_MEMBLOCK_ALIGNMENT &&
							result->AllocateShared(static_cast<u32>(result->m_layout.getSize()), alignment);
		if (!shared)
		{
			result->m_memory = dk::MemBlockMaker{g_dk_context->GetDevice(), static_cast<u32>(size)}
								   .setFlags(IMAGE_BLOCK_FLAGS | (zeroFill ? DkMemBlockFlags_ZeroFillInit : 0))
								   .create();
			if (!result->m_memory)
				return nullptr;
			MemoryTracker::RegisterMemBlock(result->m_memory, "image");
		}
		const DkMemBlock memory = shared ? result->m_sharedBlock->memory : result->m_memory;
		result->m_image.initialize(result->m_layout, memory, result->m_offset);
		if (type == DkImageType_1D || type == DkImageType_1DArray)
		{
			dk::ImageLayout copyLayout;
			maker.setType(type == DkImageType_1D ? DkImageType_2D : DkImageType_2DArray)
				.setDimensions(width, 1, depth)
				.initialize(copyLayout);
			result->m_copyImage = std::make_unique<dk::Image>();
			result->m_copyImage->initialize(copyLayout, memory, result->m_offset);
		}
		result->m_width = width;
		result->m_height = height;
		result->m_type = type;
		const dk::ImageView view{result->m_image};
		dkImageDescriptorInitialize(&result->m_descriptor, &view, false, false);
		return result;
	}

	DKImage::~DKImage()
	{
		if (m_sharedBlock && g_dk_command_buffer_mgr)
			g_dk_command_buffer_mgr->DeferCleanup([block = std::move(m_sharedBlock), offset = m_offset] { block->heap.freeOffset(offset); });
		MemoryTracker::UnregisterMemBlock(m_memory);
		DeferMemBlockDestruction(std::move(m_memory));
	}

	DkImageView DKImage::MakeView(u32 mip, u32 layer, u32 layers) const
	{
		DkImageView view;
		dkImageViewDefaults(&view, &m_image);
		view.mipLevelOffset = mip;
		view.mipLevelCount = 1;
		view.layerOffset = m_type == DkImageType_3D ? 0 : layer;
		view.layerCount = m_type == DkImageType_3D ? 0 : layers;
		return view;
	}

	DkImageView DKImage::MakeCopyView(u32 mip, u32 layer, u32 layers) const
	{
		auto view = MakeView(mip, layer, layers);
		if (m_copyImage)
			view.pImage = m_copyImage.get();
		return view;
	}
} // namespace Deko3D
