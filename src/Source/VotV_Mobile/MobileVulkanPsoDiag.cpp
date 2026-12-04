#include "MobileVulkanPsoDiag.h"
#include "MobileVulkanSpirvFix.h"
#include "MobileDeviceDiagnostics.h"
#include "MobileGraphicsBudget.h"

#include "Misc/App.h"
#include "Misc/Crc.h"
#include "Misc/ScopeLock.h"
#include "Misc/ScopeRWLock.h"
#include "RHI.h"

#if PLATFORM_ANDROID
#include "HAL/IConsoleManager.h"
#include "HAL/ThreadSafeCounter.h"
#include "Misc/DelayedAutoRegister.h"
#include <android/log.h>

#ifndef VK_USE_PLATFORM_ANDROID_KHR
	#define VK_USE_PLATFORM_ANDROID_KHR 1
#endif
#ifndef VK_NO_PROTOTYPES
	#define VK_NO_PROTOTYPES 1
#endif

#include "vulkan/vulkan.h"

#ifndef VULKANRHI_API
	#define VULKANRHI_API DLLIMPORT
#endif

// Match VulkanLoader.h declarations inside VulkanRHI so we hook the live function
// pointers called by FVulkanPipelineStateCacheManager and VulkanCommandWrappers.
namespace VulkanDynamicAPI
{
	extern VULKANRHI_API PFN_vkGetDeviceProcAddr vkGetDeviceProcAddr;
	extern VULKANRHI_API PFN_vkCreateShaderModule vkCreateShaderModule;
	extern VULKANRHI_API PFN_vkDestroyShaderModule vkDestroyShaderModule;
	extern VULKANRHI_API PFN_vkCreateDescriptorSetLayout vkCreateDescriptorSetLayout;
	extern VULKANRHI_API PFN_vkDestroyDescriptorSetLayout vkDestroyDescriptorSetLayout;
	extern VULKANRHI_API PFN_vkCreatePipelineLayout vkCreatePipelineLayout;
	extern VULKANRHI_API PFN_vkDestroyPipelineLayout vkDestroyPipelineLayout;
	extern VULKANRHI_API PFN_vkCreateRenderPass vkCreateRenderPass;
	extern VULKANRHI_API PFN_vkDestroyRenderPass vkDestroyRenderPass;
	extern VULKANRHI_API PFN_vkCreateGraphicsPipelines vkCreateGraphicsPipelines;
	extern VULKANRHI_API PFN_vkDestroyPipeline vkDestroyPipeline;
	extern VULKANRHI_API PFN_vkCmdPipelineBarrier vkCmdPipelineBarrier;
	extern VULKANRHI_API PFN_vkBeginCommandBuffer vkBeginCommandBuffer;
	extern VULKANRHI_API PFN_vkEndCommandBuffer vkEndCommandBuffer;
	extern VULKANRHI_API PFN_vkResetCommandBuffer vkResetCommandBuffer;
	extern VULKANRHI_API PFN_vkFreeCommandBuffers vkFreeCommandBuffers;
	extern VULKANRHI_API PFN_vkCreateImage vkCreateImage;
	extern VULKANRHI_API PFN_vkDestroyImage vkDestroyImage;
	extern VULKANRHI_API PFN_vkGetSwapchainImagesKHR vkGetSwapchainImagesKHR;
	extern VULKANRHI_API PFN_vkDestroySwapchainKHR vkDestroySwapchainKHR;
	extern VULKANRHI_API PFN_vkAcquireNextImageKHR vkAcquireNextImageKHR;
}

namespace
{
FCriticalSection GVulkanDiagMutex;
FRWLock GBarrierStateLock;
bool GVulkanDiagInstalled = false;

PFN_vkGetDeviceProcAddr GOrigGetDeviceProcAddr = nullptr;
PFN_vkCreateShaderModule GOrigCreateShaderModule = nullptr;
PFN_vkDestroyShaderModule GOrigDestroyShaderModule = nullptr;
PFN_vkCreateDescriptorSetLayout GOrigCreateDescriptorSetLayout = nullptr;
PFN_vkDestroyDescriptorSetLayout GOrigDestroyDescriptorSetLayout = nullptr;
PFN_vkCreatePipelineLayout GOrigCreatePipelineLayout = nullptr;
PFN_vkDestroyPipelineLayout GOrigDestroyPipelineLayout = nullptr;
PFN_vkCreateRenderPass GOrigCreateRenderPass = nullptr;
PFN_vkDestroyRenderPass GOrigDestroyRenderPass = nullptr;
PFN_vkCreateGraphicsPipelines GOrigCreateGraphicsPipelines = nullptr;
PFN_vkDestroyPipeline GOrigDestroyPipeline = nullptr;
PFN_vkCmdPipelineBarrier GOrigCmdPipelineBarrier = nullptr;
PFN_vkBeginCommandBuffer GOrigBeginCommandBuffer = nullptr;
PFN_vkEndCommandBuffer GOrigEndCommandBuffer = nullptr;
PFN_vkResetCommandBuffer GOrigResetCommandBuffer = nullptr;
PFN_vkFreeCommandBuffers GOrigFreeCommandBuffers = nullptr;
PFN_vkCreateImage GOrigCreateImage = nullptr;
PFN_vkDestroyImage GOrigDestroyImage = nullptr;
PFN_vkGetSwapchainImagesKHR GOrigGetSwapchainImagesKHR = nullptr;
PFN_vkDestroySwapchainKHR GOrigDestroySwapchainKHR = nullptr;
PFN_vkAcquireNextImageKHR GOrigAcquireNextImageKHR = nullptr;
FThreadSafeCounter GNullImageBarrierCalls;
FThreadSafeCounter GEndedCmdBarrierSkips;
FThreadSafeCounter GDeadImageBarrierSkips;
FThreadSafeCounter GSurfaceLostMappedCount;

// UE 4.27 Android BaseDeviceProfiles.ini forces r.Vulkan.DelayAcquireBackBuffer=2 (LazyAcquire),
// which leaves FVulkanBackBuffer::Surface.Image == VK_NULL_HANDLE after swapchain recreation on
// pause/resume/screen-recorder overlay -> SIGSEGV 0x130 in Adreno vkCreateFramebuffer.
// Setting 1 (DelayAcquire) with ECVF_SetByCode at TaskGraphSystemReady (before DeviceProfile CVars
// and RHIInit) overrides BaseDeviceProfiles.ini cleanly even in Shipping builds without touching PAKs.
static FDelayedAutoRegisterHelper GForceVulkanDelayAcquire1(
	EDelayedRegisterRunPhase::TaskGraphSystemReady,
	[]()
	{
		IConsoleVariable* Var = IConsoleManager::Get().FindConsoleVariable(TEXT("r.Vulkan.DelayAcquireBackBuffer"));
		if (Var)
		{
			const int32 Before = Var->GetInt();
			Var->Set(1, ECVF_SetByCode);
			const int32 After = Var->GetInt();
			__android_log_print(ANDROID_LOG_INFO, "VotVVulkan",
				"MOBILE_VULKAN_DELAY_ACQUIRE_FORCED: before=%d after=%d", Before, After);
		}
		else
		{
			__android_log_write(ANDROID_LOG_WARN, "VotVVulkan",
				"MOBILE_VULKAN_DELAY_ACQUIRE_FORCED: cvar_not_found_at_TaskGraphSystemReady");
		}
		ApplyEarlyLowRamBootCVars();
		RecordMobileEarlyBootStage("EARLY_TASKGRAPH");
	});

// Install our Vulkan SPIR-V / PSO / barrier hooks immediately after RHIInit() and BEFORE
// CompileGlobalShaderMap() & Slate renderer init (LaunchEngineLoop.cpp:2669) so ARM Mali /
// non-Adreno GPUs are protected on global SM5 shaders and first-frame Slate pipelines too.
static FDelayedAutoRegisterHelper GEarlyInstallVulkanPsoDiag(
	EDelayedRegisterRunPhase::ShaderTypesReady,
	[]()
	{
		InstallMobileVulkanPsoDiag();
		RecordMobileEarlyBootStage("POST_RHI_INIT");
	});
// FIFO-bounded handle set so long sessions never accumulate stale Vulkan handles unboundedly
// while always retaining the most recently destroyed/ended handles for resume/swapchain crash protection.
template<int32 MaxEntries>
struct FBoundedHandleSet
{
	TMap<uint64, int32> HandleToSlot;
	TArray<uint64> Ring;
	int32 WritePos = 0;

	void Add(uint64 Handle)
	{
		if (Handle == 0 || HandleToSlot.Contains(Handle))
		{
			return;
		}
		int32 Slot = 0;
		if (Ring.Num() < MaxEntries)
		{
			Slot = Ring.Add(Handle);
		}
		else
		{
			Slot = WritePos;
			const uint64 Evicted = Ring[Slot];
			if (Evicted != 0)
			{
				HandleToSlot.Remove(Evicted);
			}
			Ring[Slot] = Handle;
			WritePos = (WritePos + 1) % MaxEntries;
		}
		HandleToSlot.Add(Handle, Slot);
	}

	void Remove(uint64 Handle)
	{
		if (int32* Slot = HandleToSlot.Find(Handle))
		{
			if (*Slot >= 0 && *Slot < Ring.Num())
			{
				Ring[*Slot] = 0;
			}
			HandleToSlot.Remove(Handle);
		}
	}

	bool Contains(uint64 Handle) const
	{
		return HandleToSlot.Contains(Handle);
	}

	int32 Num() const
	{
		return HandleToSlot.Num();
	}

	void Empty()
	{
		HandleToSlot.Empty();
		Ring.Empty();
		WritePos = 0;
	}
};

FBoundedHandleSet<512> GEndedCmdBuffers;
FBoundedHandleSet<2048> GDeadImages;
TMap<uint64, TArray<uint64>> GSwapchainImages;

VkResult VKAPI_CALL Hook_vkBeginCommandBuffer(VkCommandBuffer CommandBuffer, const VkCommandBufferBeginInfo* BeginInfo)
{
	const VkResult Res = GOrigBeginCommandBuffer(CommandBuffer, BeginInfo);
	if (Res == VK_SUCCESS && CommandBuffer != VK_NULL_HANDLE)
	{
		FWriteScopeLock Lock(GBarrierStateLock);
		GEndedCmdBuffers.Remove(uint64(reinterpret_cast<uintptr_t>(CommandBuffer)));
	}
	return Res;
}

VkResult VKAPI_CALL Hook_vkEndCommandBuffer(VkCommandBuffer CommandBuffer)
{
	if (CommandBuffer != VK_NULL_HANDLE)
	{
		FWriteScopeLock Lock(GBarrierStateLock);
		GEndedCmdBuffers.Add(uint64(reinterpret_cast<uintptr_t>(CommandBuffer)));
	}
	return GOrigEndCommandBuffer(CommandBuffer);
}

VkResult VKAPI_CALL Hook_vkResetCommandBuffer(VkCommandBuffer CommandBuffer, VkCommandBufferResetFlags Flags)
{
	if (CommandBuffer != VK_NULL_HANDLE)
	{
		FWriteScopeLock Lock(GBarrierStateLock);
		GEndedCmdBuffers.Add(uint64(reinterpret_cast<uintptr_t>(CommandBuffer)));
	}
	return GOrigResetCommandBuffer(CommandBuffer, Flags);
}

void VKAPI_CALL Hook_vkFreeCommandBuffers(
	VkDevice Device, VkCommandPool CommandPool, uint32 CommandBufferCount, const VkCommandBuffer* CommandBuffers)
{
	if (CommandBuffers && CommandBufferCount > 0)
	{
		FWriteScopeLock Lock(GBarrierStateLock);
		for (uint32 Index = 0; Index < CommandBufferCount; ++Index)
		{
			if (CommandBuffers[Index] != VK_NULL_HANDLE)
			{
				GEndedCmdBuffers.Add(uint64(reinterpret_cast<uintptr_t>(CommandBuffers[Index])));
			}
		}
	}
	GOrigFreeCommandBuffers(Device, CommandPool, CommandBufferCount, CommandBuffers);
}

VkResult VKAPI_CALL Hook_vkCreateImage(
	VkDevice Device, const VkImageCreateInfo* CreateInfo, const VkAllocationCallbacks* Allocator, VkImage* OutImage)
{
	const VkResult Res = GOrigCreateImage(Device, CreateInfo, Allocator, OutImage);
	if (Res == VK_SUCCESS && OutImage && *OutImage != VK_NULL_HANDLE)
	{
		FWriteScopeLock Lock(GBarrierStateLock);
		GDeadImages.Remove(uint64(*OutImage));
	}
	return Res;
}

void VKAPI_CALL Hook_vkDestroyImage(VkDevice Device, VkImage Image, const VkAllocationCallbacks* Allocator)
{
	if (Image != VK_NULL_HANDLE)
	{
		FWriteScopeLock Lock(GBarrierStateLock);
		GDeadImages.Add(uint64(Image));
	}
	GOrigDestroyImage(Device, Image, Allocator);
}

VkResult VKAPI_CALL Hook_vkGetSwapchainImagesKHR(
	VkDevice Device, VkSwapchainKHR Swapchain, uint32* SwapchainImageCount, VkImage* SwapchainImages)
{
	const VkResult Res = GOrigGetSwapchainImagesKHR(Device, Swapchain, SwapchainImageCount, SwapchainImages);
	if ((Res == VK_SUCCESS || Res == VK_INCOMPLETE) && Swapchain != VK_NULL_HANDLE && SwapchainImageCount && SwapchainImages)
	{
		FWriteScopeLock Lock(GBarrierStateLock);
		TArray<uint64>& Tracked = GSwapchainImages.FindOrAdd(uint64(Swapchain));
		for (uint32 Index = 0; Index < *SwapchainImageCount; ++Index)
		{
			const VkImage Img = SwapchainImages[Index];
			if (Img != VK_NULL_HANDLE)
			{
				GDeadImages.Remove(uint64(Img));
				Tracked.AddUnique(uint64(Img));
			}
		}
	}
	return Res;
}

void VKAPI_CALL Hook_vkDestroySwapchainKHR(
	VkDevice Device, VkSwapchainKHR Swapchain, const VkAllocationCallbacks* Allocator)
{
	if (Swapchain != VK_NULL_HANDLE)
	{
		FWriteScopeLock Lock(GBarrierStateLock);
		if (TArray<uint64>* Images = GSwapchainImages.Find(uint64(Swapchain)))
		{
			for (uint64 Handle : *Images)
			{
				GDeadImages.Add(Handle);
			}
			GSwapchainImages.Remove(uint64(Swapchain));
		}
	}
	GOrigDestroySwapchainKHR(Device, Swapchain, Allocator);
}

VkResult VKAPI_CALL Hook_vkAcquireNextImageKHR(
	VkDevice Device, VkSwapchainKHR Swapchain, uint64_t Timeout,
	VkSemaphore Semaphore, VkFence Fence, uint32_t* ImageIndex)
{
	const VkResult Res = GOrigAcquireNextImageKHR(Device, Swapchain, Timeout, Semaphore, Fence, ImageIndex);
	// UE 4.27 FVulkanViewport::TryAcquireImageIndex() checks (NewImageIndex != -1),
	// which treats EStatus::SurfaceLost (-2) as a valid array index in DelayAcquire mode!
	// Mapping VK_ERROR_SURFACE_LOST_KHR -> VK_ERROR_OUT_OF_DATE_KHR routes cleanly through
	// bFailedToDelayAcquireBackbuffer -> RecreateSwapchain(WindowHandle) (which recreates both Surface & SwapChain).
	if (Res == VK_ERROR_SURFACE_LOST_KHR)
	{
		const int32 Count = GSurfaceLostMappedCount.Increment();
		if (Count <= 16)
		{
			__android_log_print(ANDROID_LOG_WARN, "VotVVulkan",
				"MOBILE_VULKAN_SURFACE_LOST_MAPPED_TO_OUT_OF_DATE: call=%d", Count);
		}
		return VK_ERROR_OUT_OF_DATE_KHR;
	}
	return Res;
}

VKAPI_ATTR void VKAPI_CALL Hook_vkCmdPipelineBarrier(
	VkCommandBuffer CommandBuffer, VkPipelineStageFlags SrcStageMask, VkPipelineStageFlags DstStageMask,
	VkDependencyFlags DependencyFlags, uint32 MemoryBarrierCount, const VkMemoryBarrier* MemoryBarriers,
	uint32 BufferBarrierCount, const VkBufferMemoryBarrier* BufferBarriers,
	uint32 ImageBarrierCount, const VkImageMemoryBarrier* ImageBarriers)
{
	if (CommandBuffer == VK_NULL_HANDLE)
	{
		return;
	}

	bool bCmdEnded = false;
	bool bHasDeadImage = false;
	uint32 FirstMissingImage = ImageBarrierCount;
	{
		FReadScopeLock ReadLock(GBarrierStateLock);
		bCmdEnded = (GEndedCmdBuffers.Num() > 0) && GEndedCmdBuffers.Contains(uint64(reinterpret_cast<uintptr_t>(CommandBuffer)));
		if (!bCmdEnded && ImageBarrierCount > 0)
		{
			if (!ImageBarriers)
			{
				FirstMissingImage = 0;
			}
			else
			{
				const bool bCheckDead = (GDeadImages.Num() > 0);
				for (uint32 Index = 0; Index < ImageBarrierCount; ++Index)
				{
					const VkImage Img = ImageBarriers[Index].image;
					if (Img == VK_NULL_HANDLE)
					{
						if (FirstMissingImage == ImageBarrierCount) { FirstMissingImage = Index; }
					}
					else if (bCheckDead && GDeadImages.Contains(uint64(Img)))
					{
						bHasDeadImage = true;
					}
				}
			}
		}
	}

	if (bCmdEnded)
	{
		const int32 Skips = GEndedCmdBarrierSkips.Increment();
		if (Skips <= 8)
		{
			__android_log_print(ANDROID_LOG_WARN, "VotVVulkan",
				"MOBILE_VULKAN_ENDED_CMDBUFFER_BARRIER_SKIPPED: call=%d imgCount=%u bufCount=%u memCount=%u",
				Skips, ImageBarrierCount, BufferBarrierCount, MemoryBarrierCount);
		}
		return;
	}

	bool bBadBuffer = false;
	if (BufferBarrierCount > 0)
	{
		if (!BufferBarriers)
		{
			bBadBuffer = true;
		}
		else
		{
			for (uint32 Index = 0; Index < BufferBarrierCount; ++Index)
			{
				if (BufferBarriers[Index].buffer == VK_NULL_HANDLE)
				{
					bBadBuffer = true;
					break;
				}
			}
		}
	}

	if (FirstMissingImage == ImageBarrierCount && !bHasDeadImage && !bBadBuffer)
	{
		GOrigCmdPipelineBarrier(CommandBuffer, SrcStageMask, DstStageMask, DependencyFlags,
			MemoryBarrierCount, MemoryBarriers, BufferBarrierCount, BufferBarriers, ImageBarrierCount, ImageBarriers);
		return;
	}

	// UE's Shipping transition path can submit a barrier for an image or buffer with
	// no handle or a swapchain image destroyed during pause/sleep. Preserve valid sync only.
	TArray<VkBufferMemoryBarrier, TInlineAllocator<8>> ValidBuffers;
	if (BufferBarrierCount > 0 && BufferBarriers)
	{
		for (uint32 Index = 0; Index < BufferBarrierCount; ++Index)
		{
			if (BufferBarriers[Index].buffer != VK_NULL_HANDLE)
			{
				ValidBuffers.Add(BufferBarriers[Index]);
			}
		}
	}

	TArray<VkImageMemoryBarrier, TInlineAllocator<8>> ValidImages;
	if (ImageBarrierCount > 0 && ImageBarriers)
	{
		FReadScopeLock ReadLock(GBarrierStateLock);
		ValidImages.Reserve(ImageBarrierCount);
		for (uint32 Index = 0; Index < ImageBarrierCount; ++Index)
		{
			const VkImage Img = ImageBarriers[Index].image;
			if (Img != VK_NULL_HANDLE && !GDeadImages.Contains(uint64(Img)))
			{
				ValidImages.Add(ImageBarriers[Index]);
			}
		}
	}

	if (FirstMissingImage < ImageBarrierCount && ImageBarriers)
	{
		const int32 GuardedCall = GNullImageBarrierCalls.Increment();
		if (GuardedCall <= 8)
		{
			const VkImageMemoryBarrier& Missing = ImageBarriers[FirstMissingImage];
			__android_log_print(ANDROID_LOG_WARN, "VotVVulkan",
				"MOBILE_VULKAN_NULL_IMAGE_BARRIER: call=%d dropped=%u remaining=%d oldLayout=%d newLayout=%d aspect=%u baseMip=%u mipCount=%u baseLayer=%u layerCount=%u",
				GuardedCall, ImageBarrierCount - uint32(ValidImages.Num()), ValidImages.Num(), int32(Missing.oldLayout),
				int32(Missing.newLayout), Missing.subresourceRange.aspectMask, Missing.subresourceRange.baseMipLevel,
				Missing.subresourceRange.levelCount, Missing.subresourceRange.baseArrayLayer, Missing.subresourceRange.layerCount);
		}
	}
	if (bHasDeadImage)
	{
		const int32 DeadSkips = GDeadImageBarrierSkips.Increment();
		if (DeadSkips <= 8)
		{
			__android_log_print(ANDROID_LOG_WARN, "VotVVulkan",
				"MOBILE_VULKAN_DEAD_IMAGE_BARRIER_DROPPED: call=%d imgBefore=%u imgAfter=%d",
				DeadSkips, ImageBarrierCount, ValidImages.Num());
		}
	}

	if (MemoryBarrierCount == 0 && ValidBuffers.Num() == 0 && ValidImages.Num() == 0)
	{
		return;
	}

	GOrigCmdPipelineBarrier(CommandBuffer, SrcStageMask, DstStageMask, DependencyFlags,
		MemoryBarrierCount, MemoryBarriers,
		uint32(ValidBuffers.Num()), ValidBuffers.Num() > 0 ? ValidBuffers.GetData() : nullptr,
		uint32(ValidImages.Num()), ValidImages.Num() > 0 ? ValidImages.GetData() : nullptr);
}

struct FTrackedShaderModule
{
	uint32 CodeSize = 0;
	uint32 Crc32 = 0;
	TArray<uint32> Capabilities;
	bool bHasConflictingSampleMask = false;
	TArray<uint32> ConflictingSpirvWords;
	VkShaderModule FixedModuleStripOut = VK_NULL_HANDLE;
	VkShaderModule FixedModuleKeepOut = VK_NULL_HANDLE;
};

struct FTrackedSetLayout
{
	uint32 BindingCount = 0;
	VkShaderStageFlags StageFlags = 0;
	uint32 SampledOrCombined = 0;
	uint32 UniformBuffers = 0;
	uint32 StorageResources = 0;
	uint32 InputAttachments = 0;
};

struct FTrackedPipelineLayout
{
	TArray<uint64> SetLayoutHandles;
	uint32 PushConstantRangeCount = 0;
	uint32 PushConstantBytes = 0;
};

struct FTrackedSubpass
{
	TArray<uint32> ColorAttachmentIndices;
	uint32 DepthAttachmentIndex = VK_ATTACHMENT_UNUSED;
	uint32 InputAttachmentCount = 0;
};

struct FTrackedRenderPass
{
	TArray<uint32> AttachmentFormats;
	TArray<uint32> AttachmentSamples;
	TArray<FTrackedSubpass> Subpasses;
};

TMap<uint64, FTrackedShaderModule> GTrackedShaders;
TMap<uint64, FTrackedSetLayout> GTrackedSetLayouts;
TMap<uint64, FTrackedPipelineLayout> GTrackedPipelineLayouts;
TMap<uint64, FTrackedRenderPass> GTrackedRenderPasses;

const TCHAR* VkResultToString(VkResult Result)
{
	switch (Result)
	{
	case VK_SUCCESS: return TEXT("VK_SUCCESS");
	case VK_NOT_READY: return TEXT("VK_NOT_READY");
	case VK_TIMEOUT: return TEXT("VK_TIMEOUT");
	case VK_INCOMPLETE: return TEXT("VK_INCOMPLETE");
	case VK_ERROR_OUT_OF_HOST_MEMORY: return TEXT("VK_ERROR_OUT_OF_HOST_MEMORY");
	case VK_ERROR_OUT_OF_DEVICE_MEMORY: return TEXT("VK_ERROR_OUT_OF_DEVICE_MEMORY");
	case VK_ERROR_INITIALIZATION_FAILED: return TEXT("VK_ERROR_INITIALIZATION_FAILED");
	case VK_ERROR_DEVICE_LOST: return TEXT("VK_ERROR_DEVICE_LOST");
	case VK_ERROR_MEMORY_MAP_FAILED: return TEXT("VK_ERROR_MEMORY_MAP_FAILED");
	case VK_ERROR_LAYER_NOT_PRESENT: return TEXT("VK_ERROR_LAYER_NOT_PRESENT");
	case VK_ERROR_EXTENSION_NOT_PRESENT: return TEXT("VK_ERROR_EXTENSION_NOT_PRESENT");
	case VK_ERROR_FEATURE_NOT_PRESENT: return TEXT("VK_ERROR_FEATURE_NOT_PRESENT");
	case VK_ERROR_INCOMPATIBLE_DRIVER: return TEXT("VK_ERROR_INCOMPATIBLE_DRIVER");
	case VK_ERROR_UNKNOWN: return TEXT("VK_ERROR_UNKNOWN");
	case VK_ERROR_INVALID_SHADER_NV: return TEXT("VK_ERROR_INVALID_SHADER_NV");
	default: return TEXT("VK_ERROR_OTHER");
	}
}

void ScanSpirvCapabilities(const uint32* Code, SIZE_T CodeSizeBytes, TArray<uint32>& OutCaps)
{
	if (!Code || CodeSizeBytes < 20)
	{
		return;
	}
	const uint32 WordCountTotal = uint32(CodeSizeBytes / sizeof(uint32));
	if (WordCountTotal < 5 || Code[0] != 0x07230203u) // SpvMagicNumber
	{
		return;
	}
	constexpr uint32 OpCapability = 17u;
	uint32 Cursor = 5;
	uint32 Scanned = 0;
	while (Cursor < WordCountTotal && Scanned < 256)
	{
		const uint32 Header = Code[Cursor];
		const uint32 InstWords = Header >> 16;
		const uint32 Opcode = Header & 0xFFFFu;
		if (InstWords == 0 || Cursor + InstWords > WordCountTotal)
		{
			break;
		}
		if (Opcode == OpCapability && InstWords >= 2)
		{
			OutCaps.AddUnique(Code[Cursor + 1]);
		}
		Cursor += InstWords;
		++Scanned;
	}
}

void EmitDiagLine(const FString& Line)
{
	UE_LOG(LogTemp, Error, TEXT("%s"), *Line);
	FPlatformMisc::LowLevelOutputDebugStringf(TEXT("%s\n"), *Line);
}

bool IsDualSrcBlendFactor(VkBlendFactor Factor)
{
	return Factor == VK_BLEND_FACTOR_SRC1_COLOR
		|| Factor == VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR
		|| Factor == VK_BLEND_FACTOR_SRC1_ALPHA
		|| Factor == VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA;
}

VkBlendFactor DowngradeDualSrcBlendFactor(VkBlendFactor Factor)
{
	switch (Factor)
	{
	case VK_BLEND_FACTOR_SRC1_COLOR: return VK_BLEND_FACTOR_SRC_COLOR;
	case VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
	case VK_BLEND_FACTOR_SRC1_ALPHA: return VK_BLEND_FACTOR_SRC_ALPHA;
	case VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
	default: return Factor;
	}
}

struct FSanitizedGraphicsPipeline
{
	VkGraphicsPipelineCreateInfo Info{};
	TArray<VkPipelineShaderStageCreateInfo> Stages;
	TArray<VkPipelineColorBlendAttachmentState> BlendAttachments;
	VkPipelineColorBlendStateCreateInfo ColorBlend{};
	VkPipelineRasterizationStateCreateInfo Rasterization{};
	VkPipelineDepthStencilStateCreateInfo DepthStencil{};
	VkPipelineTessellationStateCreateInfo Tessellation{};
	VkPipelineMultisampleStateCreateInfo Multisample{};
	VkPipelineDynamicStateCreateInfo DynamicState{};
	TArray<VkDynamicState> DynamicStates;

	bool bModified = false;
	FString SanitizationNotes;

	void InitFrom(const VkGraphicsPipelineCreateInfo& Src, const FTrackedRenderPass* TrackedRP)
	{
		Info = Src;

		if (Src.stageCount > 0 && Src.pStages)
		{
			Stages.Append(Src.pStages, Src.stageCount);
			Info.pStages = Stages.GetData();
		}

		if (Src.pColorBlendState)
		{
			ColorBlend = *Src.pColorBlendState;
			if (ColorBlend.logicOpEnable != VK_FALSE)
			{
				ColorBlend.logicOpEnable = VK_FALSE;
				bModified = true;
				SanitizationNotes += TEXT("logicOpOff;");
			}
			if (ColorBlend.attachmentCount > 0 && ColorBlend.pAttachments)
			{
				BlendAttachments.Append(ColorBlend.pAttachments, ColorBlend.attachmentCount);
				if (TrackedRP && Src.subpass < uint32(TrackedRP->Subpasses.Num()))
				{
					const uint32 SubpassColors = uint32(TrackedRP->Subpasses[Src.subpass].ColorAttachmentIndices.Num());
					if (ColorBlend.attachmentCount > SubpassColors)
					{
						ColorBlend.attachmentCount = SubpassColors;
						BlendAttachments.SetNum(SubpassColors);
						bModified = true;
						SanitizationNotes += FString::Printf(TEXT("clampColorAtt:%u;"), SubpassColors);
					}
				}
				// Adreno 660 limits maxFragmentDualSrcAttachments=1.
				if (ColorBlend.attachmentCount > 1)
				{
					for (VkPipelineColorBlendAttachmentState& Att : BlendAttachments)
					{
						if (IsDualSrcBlendFactor(Att.srcColorBlendFactor))
						{
							Att.srcColorBlendFactor = DowngradeDualSrcBlendFactor(Att.srcColorBlendFactor);
							bModified = true;
							SanitizationNotes += TEXT("dualSrc;");
						}
						if (IsDualSrcBlendFactor(Att.dstColorBlendFactor))
						{
							Att.dstColorBlendFactor = DowngradeDualSrcBlendFactor(Att.dstColorBlendFactor);
							bModified = true;
							SanitizationNotes += TEXT("dualDst;");
						}
						if (IsDualSrcBlendFactor(Att.srcAlphaBlendFactor))
						{
							Att.srcAlphaBlendFactor = DowngradeDualSrcBlendFactor(Att.srcAlphaBlendFactor);
							bModified = true;
							SanitizationNotes += TEXT("dualSrcA;");
						}
						if (IsDualSrcBlendFactor(Att.dstAlphaBlendFactor))
						{
							Att.dstAlphaBlendFactor = DowngradeDualSrcBlendFactor(Att.dstAlphaBlendFactor);
							bModified = true;
							SanitizationNotes += TEXT("dualDstA;");
						}
					}
				}
				ColorBlend.pAttachments = BlendAttachments.GetData();
			}
			Info.pColorBlendState = &ColorBlend;
		}

		if (Src.pRasterizationState)
		{
			Rasterization = *Src.pRasterizationState;
			// Adreno & ARM Mali wideLines=0 requires lineWidth == 1.0f.
			if (!FMath::IsNearlyEqual(Rasterization.lineWidth, 1.0f))
			{
				Rasterization.lineWidth = 1.0f;
				bModified = true;
				SanitizationNotes += TEXT("lineWidth1;");
			}
			// Android gameplay never needs wireframe/point fill; Mali/PowerVR drivers with fillModeNonSolid=0 reject non-FILL.
			if (Rasterization.polygonMode != VK_POLYGON_MODE_FILL)
			{
				Rasterization.polygonMode = VK_POLYGON_MODE_FILL;
				bModified = true;
				SanitizationNotes += TEXT("polyFill;");
			}
			Info.pRasterizationState = &Rasterization;
		}

		if (Src.pDepthStencilState)
		{
			DepthStencil = *Src.pDepthStencilState;
			// UE 4.27 VulkanState.cpp sets depthBoundsTestEnable without checking GSupportsDepthBoundsTest.
			// ARM Mali GPUs (e.g. Mali-G615 on Poco X6 Pro) have depthBounds=0 and can fail/crash if enabled.
			if (!GSupportsDepthBoundsTest && DepthStencil.depthBoundsTestEnable != VK_FALSE)
			{
				DepthStencil.depthBoundsTestEnable = VK_FALSE;
				bModified = true;
				SanitizationNotes += TEXT("noDepthBounds;");
			}
			Info.pDepthStencilState = &DepthStencil;
		}

		if (Src.pTessellationState)
		{
			Tessellation = *Src.pTessellationState;
			if (Tessellation.patchControlPoints == 0)
			{
				Tessellation.patchControlPoints = 3;
				bModified = true;
				SanitizationNotes += TEXT("patchCP3;");
			}
			Info.pTessellationState = &Tessellation;
		}

		if (Src.pMultisampleState)
		{
			Multisample = *Src.pMultisampleState;
			if (Multisample.rasterizationSamples == 0)
			{
				Multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
				bModified = true;
				SanitizationNotes += TEXT("samples1;");
			}
			// ARM Mali does not support alphaToOne.
			if (Multisample.alphaToOneEnable != VK_FALSE)
			{
				Multisample.alphaToOneEnable = VK_FALSE;
				bModified = true;
				SanitizationNotes += TEXT("noAlphaToOne;");
			}
			Info.pMultisampleState = &Multisample;
		}

		if (Src.pDynamicState)
		{
			DynamicState = *Src.pDynamicState;
			if (DynamicState.dynamicStateCount > 0 && DynamicState.pDynamicStates)
			{
				DynamicStates.Append(DynamicState.pDynamicStates, DynamicState.dynamicStateCount);
				if (!GSupportsDepthBoundsTest && DynamicStates.Remove(VK_DYNAMIC_STATE_DEPTH_BOUNDS) > 0)
				{
					bModified = true;
					SanitizationNotes += TEXT("stripDynDepthBounds;");
				}
				if (DynamicStates.Num() > 0)
				{
					DynamicState.dynamicStateCount = uint32(DynamicStates.Num());
					DynamicState.pDynamicStates = DynamicStates.GetData();
					Info.pDynamicState = &DynamicState;
				}
				else
				{
					Info.pDynamicState = nullptr;
				}
			}
			else
			{
				Info.pDynamicState = &DynamicState;
			}
		}
	}
};

void LogFailedGraphicsPipeline(
	uint32 Index,
	VkResult Result,
	VkPipelineCache PipelineCache,
	const VkGraphicsPipelineCreateInfo& Info,
	const FTrackedRenderPass* TrackedRP,
	const FTrackedPipelineLayout* TrackedLayout)
{
	const uint32 AttachmentCount = Info.pColorBlendState ? Info.pColorBlendState->attachmentCount : 0;
	const uint32 LogicOpEnable = Info.pColorBlendState ? uint32(Info.pColorBlendState->logicOpEnable) : 0;
	const uint32 PatchCP = Info.pTessellationState ? Info.pTessellationState->patchControlPoints : 0;
	const uint32 Topology = Info.pInputAssemblyState ? uint32(Info.pInputAssemblyState->topology) : 0;
	const uint32 DepthBoundsEn = Info.pDepthStencilState ? uint32(Info.pDepthStencilState->depthBoundsTestEnable) : 0;
	const uint32 DepthTestEn = Info.pDepthStencilState ? uint32(Info.pDepthStencilState->depthTestEnable) : 0;
	const uint32 DepthWriteEn = Info.pDepthStencilState ? uint32(Info.pDepthStencilState->depthWriteEnable) : 0;
	const uint32 StencilEn = Info.pDepthStencilState ? uint32(Info.pDepthStencilState->stencilTestEnable) : 0;
	const uint32 PolyMode = Info.pRasterizationState ? uint32(Info.pRasterizationState->polygonMode) : 0;
	const uint32 CullMode = Info.pRasterizationState ? uint32(Info.pRasterizationState->cullMode) : 0;
	const float LineWidth = Info.pRasterizationState ? Info.pRasterizationState->lineWidth : 1.0f;
	const uint32 Samples = Info.pMultisampleState ? uint32(Info.pMultisampleState->rasterizationSamples) : 1;

	uint32 StageMask = 0;
	FString StageDetails;
	FString RPDetails = TEXT("untracked");
	FString LayoutDetails = TEXT("untracked");

	{
		FScopeLock Lock(&GVulkanDiagMutex);
		for (uint32 s = 0; s < Info.stageCount && Info.pStages; ++s)
		{
			const VkPipelineShaderStageCreateInfo& Stage = Info.pStages[s];
			StageMask |= uint32(Stage.stage);
			const FTrackedShaderModule* Mod = GTrackedShaders.Find(uint64(Stage.module));
			FString CapsStr;
			if (Mod && Mod->Capabilities.Num() > 0)
			{
				for (int32 c = 0; c < Mod->Capabilities.Num(); ++c)
				{
					if (c > 0) { CapsStr += TEXT(","); }
					CapsStr += FString::FromInt(int32(Mod->Capabilities[c]));
				}
			}
			else
			{
				CapsStr = TEXT("-");
			}
			StageDetails += FString::Printf(
				TEXT("[stage=0x%x mod=0x%llx size=%u crc=0x%08x entry=%s caps=(%s)] "),
				uint32(Stage.stage),
				uint64(Stage.module),
				Mod ? Mod->CodeSize : 0u,
				Mod ? Mod->Crc32 : 0u,
				Stage.pName ? ANSI_TO_TCHAR(Stage.pName) : TEXT("null"),
				*CapsStr);
		}

		if (TrackedRP)
		{
			FString Fmts;
			for (int32 a = 0; a < TrackedRP->AttachmentFormats.Num(); ++a)
			{
				if (a > 0) { Fmts += TEXT(","); }
				Fmts += FString::Printf(TEXT("%u@%ux"), TrackedRP->AttachmentFormats[a], TrackedRP->AttachmentSamples[a]);
			}
			FString SubStr = TEXT("oob");
			if (Info.subpass < uint32(TrackedRP->Subpasses.Num()))
			{
				const FTrackedSubpass& Sub = TrackedRP->Subpasses[Info.subpass];
				FString ColIdx;
				for (int32 c = 0; c < Sub.ColorAttachmentIndices.Num(); ++c)
				{
					if (c > 0) { ColIdx += TEXT(","); }
					const uint32 Idx = Sub.ColorAttachmentIndices[c];
					const uint32 Fmt = (Idx < uint32(TrackedRP->AttachmentFormats.Num())) ? TrackedRP->AttachmentFormats[Idx] : 0;
					ColIdx += FString::Printf(TEXT("%u(vk=%u)"), Idx, Fmt);
				}
				const uint32 DepthFmt = (Sub.DepthAttachmentIndex < uint32(TrackedRP->AttachmentFormats.Num()))
					? TrackedRP->AttachmentFormats[Sub.DepthAttachmentIndex]
					: 0;
				SubStr = FString::Printf(TEXT("colors=[%s] depth=%u(vk=%u) inputs=%u"),
					*ColIdx, Sub.DepthAttachmentIndex, DepthFmt, Sub.InputAttachmentCount);
			}
			RPDetails = FString::Printf(TEXT("atts=[%s] sub(%u):%s"), *Fmts, Info.subpass, *SubStr);
		}

		if (TrackedLayout)
		{
			FString SetDesc;
			for (int32 s = 0; s < TrackedLayout->SetLayoutHandles.Num(); ++s)
			{
				if (s > 0) { SetDesc += TEXT(" "); }
				const FTrackedSetLayout* SetInfo = GTrackedSetLayouts.Find(TrackedLayout->SetLayoutHandles[s]);
				if (SetInfo)
				{
					SetDesc += FString::Printf(TEXT("s%d(b=%u,st=0x%x,smp=%u,ub=%u,ssbo=%u,inp=%u)"),
						s, SetInfo->BindingCount, uint32(SetInfo->StageFlags),
						SetInfo->SampledOrCombined, SetInfo->UniformBuffers,
						SetInfo->StorageResources, SetInfo->InputAttachments);
				}
				else
				{
					SetDesc += FString::Printf(TEXT("s%d(untracked)"), s);
				}
			}
			LayoutDetails = FString::Printf(TEXT("sets=%d push=%u/%uB [%s]"),
				TrackedLayout->SetLayoutHandles.Num(),
				TrackedLayout->PushConstantRangeCount,
				TrackedLayout->PushConstantBytes,
				*SetDesc);
		}
	}

	FString BlendDetails;
	if (Info.pColorBlendState && Info.pColorBlendState->pAttachments)
	{
		for (uint32 b = 0; b < Info.pColorBlendState->attachmentCount; ++b)
		{
			const VkPipelineColorBlendAttachmentState& Att = Info.pColorBlendState->pAttachments[b];
			if (b > 0) { BlendDetails += TEXT(" "); }
			BlendDetails += FString::Printf(TEXT("a%u(en=%u,sc=%u,dc=%u,sa=%u,da=%u,m=0x%x)"),
				b, uint32(Att.blendEnable), uint32(Att.srcColorBlendFactor), uint32(Att.dstColorBlendFactor),
				uint32(Att.srcAlphaBlendFactor), uint32(Att.dstAlphaBlendFactor), uint32(Att.colorWriteMask));
		}
	}

	FString DynDetails;
	if (Info.pDynamicState && Info.pDynamicState->pDynamicStates)
	{
		for (uint32 d = 0; d < Info.pDynamicState->dynamicStateCount; ++d)
		{
			if (d > 0) { DynDetails += TEXT(","); }
			DynDetails += FString::FromInt(int32(Info.pDynamicState->pDynamicStates[d]));
		}
	}

	const uint32 VertBindCount = Info.pVertexInputState ? Info.pVertexInputState->vertexBindingDescriptionCount : 0;
	const uint32 VertAttrCount = Info.pVertexInputState ? Info.pVertexInputState->vertexAttributeDescriptionCount : 0;

	EmitDiagLine(FString::Printf(
		TEXT("MOBILE_VULKAN_PSO_FAIL[%u]: result=%d (%s) cache=0x%llx subpass=%u stageMask=0x%x cbAtt=%u logicOp=%u patchCP=%u topo=%u poly=%u cull=%u lw=%.2f dt=%u dw=%u db=%u st=%u smp=%u vb=%u va=%u dyn=[%s]"),
		Index, int32(Result), VkResultToString(Result), uint64(PipelineCache),
		Info.subpass, StageMask, AttachmentCount, LogicOpEnable, PatchCP,
		Topology, PolyMode, CullMode, LineWidth,
		DepthTestEn, DepthWriteEn, DepthBoundsEn, StencilEn, Samples,
		VertBindCount, VertAttrCount, *DynDetails));
	EmitDiagLine(FString::Printf(
		TEXT("MOBILE_VULKAN_PSO_DETAIL[%u]: rp=(%s) layout=(%s) blend=[%s] stages=(%s)"),
		Index, *RPDetails, *LayoutDetails, *BlendDetails, *StageDetails));
}

bool GetOrCreateSanitizedSampleMaskModule(
	VkDevice Device,
	VkShaderModule OrigModule,
	bool bStripOutput,
	const VkAllocationCallbacks* Allocator,
	uint32& OutOrigCrc,
	VkShaderModule& OutModule,
	bool& bOutUncachedTemp)
{
	OutOrigCrc = 0;
	OutModule = VK_NULL_HANDLE;
	bOutUncachedTemp = false;

	TArray<uint32> OrigWords;
	{
		FScopeLock Lock(&GVulkanDiagMutex);
		const FTrackedShaderModule* Mod = GTrackedShaders.Find(uint64(OrigModule));
		if (!Mod || !Mod->bHasConflictingSampleMask || Mod->ConflictingSpirvWords.Num() < 5)
		{
			return false;
		}
		OutOrigCrc = Mod->Crc32;
		const VkShaderModule Cached = bStripOutput ? Mod->FixedModuleStripOut : Mod->FixedModuleKeepOut;
		if (Cached != VK_NULL_HANDLE)
		{
			OutModule = Cached;
			return true;
		}
		OrigWords = Mod->ConflictingSpirvWords;
	}

	if (!GOrigCreateShaderModule)
	{
		return false;
	}

	TArray<uint32> FixedWords;
	if (!MobileVulkanSpirvFix::SanitizeAdrenoSampleMaskSpirv(
			OrigWords.GetData(),
			static_cast<size_t>(OrigWords.Num()),
			bStripOutput,
			FixedWords) ||
		FixedWords.Num() < 5)
	{
		return false;
	}

	VkShaderModuleCreateInfo Sci{};
	Sci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
	Sci.codeSize = static_cast<size_t>(FixedWords.Num()) * sizeof(uint32);
	Sci.pCode = FixedWords.GetData();

	VkShaderModule Created = VK_NULL_HANDLE;
	if (GOrigCreateShaderModule(Device, &Sci, Allocator, &Created) != VK_SUCCESS || Created == VK_NULL_HANDLE)
	{
		return false;
	}

	VkShaderModule DuplicateToDestroy = VK_NULL_HANDLE;
	{
		FScopeLock Lock(&GVulkanDiagMutex);
		if (FTrackedShaderModule* Mod = GTrackedShaders.Find(uint64(OrigModule)))
		{
			VkShaderModule& Slot = bStripOutput ? Mod->FixedModuleStripOut : Mod->FixedModuleKeepOut;
			if (Slot == VK_NULL_HANDLE)
			{
				Slot = Created;
				OutModule = Created;
			}
			else
			{
				DuplicateToDestroy = Created;
				OutModule = Slot;
			}
		}
		else
		{
			OutModule = Created;
			bOutUncachedTemp = true;
		}
	}

	if (DuplicateToDestroy != VK_NULL_HANDLE && GOrigDestroyShaderModule)
	{
		GOrigDestroyShaderModule(Device, DuplicateToDestroy, Allocator);
	}
	return OutModule != VK_NULL_HANDLE;
}

bool TryRecoverSinglePipeline(
	VkDevice Device,
	VkPipelineCache OriginalCache,
	const VkGraphicsPipelineCreateInfo& BaseInfo,
	const FTrackedRenderPass* TrackedRP,
	const VkAllocationCallbacks* Allocator,
	VkPipeline& OutPipeline)
{
	OutPipeline = VK_NULL_HANDLE;
	if (!GOrigCreateGraphicsPipelines)
	{
		return false;
	}

	int32 FragStageIdx = INDEX_NONE;
	VkShaderModule OrigFragMod = VK_NULL_HANDLE;
	for (uint32 s = 0; s < BaseInfo.stageCount && BaseInfo.pStages; ++s)
	{
		if ((BaseInfo.pStages[s].stage & VK_SHADER_STAGE_FRAGMENT_BIT) != 0 && BaseInfo.pStages[s].module != VK_NULL_HANDLE)
		{
			FragStageIdx = int32(s);
			OrigFragMod = BaseInfo.pStages[s].module;
			break;
		}
	}

	if (FragStageIdx != INDEX_NONE)
	{
		const bool bPreferStripOut = (!BaseInfo.pMultisampleState || BaseInfo.pMultisampleState->rasterizationSamples <= VK_SAMPLE_COUNT_1_BIT);
		const bool StripModes[2] = { bPreferStripOut, !bPreferStripOut };
		for (int32 ModeIdx = 0; ModeIdx < 2; ++ModeIdx)
		{
			const bool bStripOut = StripModes[ModeIdx];
			uint32 OrigCrc = 0;
			VkShaderModule FixedMod = VK_NULL_HANDLE;
			bool bUncachedTemp = false;
			if (!GetOrCreateSanitizedSampleMaskModule(Device, OrigFragMod, bStripOut, Allocator, OrigCrc, FixedMod, bUncachedTemp))
			{
				break;
			}

			for (int32 SanitizePass = 0; SanitizePass < 2; ++SanitizePass)
			{
				FSanitizedGraphicsPipeline Copy;
				Copy.InitFrom(BaseInfo, TrackedRP);
				Copy.Stages[FragStageIdx].module = FixedMod;
				if (SanitizePass == 1)
				{
					if (Copy.Info.pDepthStencilState)
					{
						Copy.DepthStencil.depthBoundsTestEnable = VK_FALSE;
					}
					if (Copy.Info.pRasterizationState)
					{
						Copy.Rasterization.depthClampEnable = VK_FALSE;
					}
					if (Copy.Info.pMultisampleState)
					{
						Copy.Multisample.alphaToOneEnable = VK_FALSE;
						Copy.Multisample.sampleShadingEnable = VK_FALSE;
					}
				}

				VkPipeline Candidate = VK_NULL_HANDLE;
				const VkResult Res = GOrigCreateGraphicsPipelines(Device, VK_NULL_HANDLE, 1, &Copy.Info, Allocator, &Candidate);
				if (Res == VK_SUCCESS && Candidate != VK_NULL_HANDLE)
				{
					if (bUncachedTemp && GOrigDestroyShaderModule)
					{
						GOrigDestroyShaderModule(Device, FixedMod, Allocator);
					}
					OutPipeline = Candidate;
					EmitDiagLine(FString::Printf(
						TEXT("MOBILE_VULKAN_PSO_RECOVERED: strategy=strip_sample_mask_in_%s%s origCrc=0x%08x origMod=0x%llx fixedMod=0x%llx pipeline=0x%llx"),
						bStripOut ? TEXT("and_out") : TEXT("only"),
						(SanitizePass == 1) ? TEXT("_sanitized") : TEXT(""),
						OrigCrc,
						uint64(OrigFragMod),
						uint64(FixedMod),
						uint64(Candidate)));
					return true;
				}
				if (Candidate != VK_NULL_HANDLE && GOrigDestroyPipeline)
				{
					GOrigDestroyPipeline(Device, Candidate, Allocator);
				}
			}

			if (bUncachedTemp && GOrigDestroyShaderModule)
			{
				GOrigDestroyShaderModule(Device, FixedMod, Allocator);
			}
		}
	}

	struct FAttempt
	{
		const TCHAR* Name;
		VkPipelineCache Cache;
		bool bDisableDepthBounds;
		bool bStripDynDepthBounds;
		bool bDisableOptionalRasterMsaa;
		bool bStripAllDualSrc;
	};

	TArray<FAttempt, TInlineAllocator<6>> Attempts;
	if (OriginalCache != VK_NULL_HANDLE)
	{
		Attempts.Add({ TEXT("null_pipeline_cache"), VK_NULL_HANDLE, false, false, false, false });
	}
	if (BaseInfo.pDepthStencilState && BaseInfo.pDepthStencilState->depthBoundsTestEnable != VK_FALSE)
	{
		Attempts.Add({ TEXT("disable_depth_bounds"), VK_NULL_HANDLE, true, true, false, false });
	}
	if ((BaseInfo.pRasterizationState && BaseInfo.pRasterizationState->depthClampEnable != VK_FALSE) ||
		(BaseInfo.pMultisampleState && (BaseInfo.pMultisampleState->alphaToOneEnable != VK_FALSE || BaseInfo.pMultisampleState->sampleShadingEnable != VK_FALSE)))
	{
		Attempts.Add({ TEXT("disable_optional_raster_msaa"), VK_NULL_HANDLE, false, false, true, false });
	}
	// ARM Mali GPUs with dualSrcBlend=0 reject SRC1_* factors even when attachmentCount == 1.
	if (BaseInfo.pColorBlendState && BaseInfo.pColorBlendState->attachmentCount == 1 && BaseInfo.pColorBlendState->pAttachments)
	{
		const VkPipelineColorBlendAttachmentState& Att0 = BaseInfo.pColorBlendState->pAttachments[0];
		if (IsDualSrcBlendFactor(Att0.srcColorBlendFactor) || IsDualSrcBlendFactor(Att0.dstColorBlendFactor) ||
			IsDualSrcBlendFactor(Att0.srcAlphaBlendFactor) || IsDualSrcBlendFactor(Att0.dstAlphaBlendFactor))
		{
			Attempts.Add({ TEXT("strip_single_att_dual_src"), VK_NULL_HANDLE, true, true, true, true });
		}
	}
	else if (OriginalCache == VK_NULL_HANDLE)
	{
		Attempts.Add({ TEXT("strip_dyn_depth_bounds"), VK_NULL_HANDLE, true, true, true, true });
	}

	for (const FAttempt& Attempt : Attempts)
	{
		FSanitizedGraphicsPipeline Copy;
		Copy.InitFrom(BaseInfo, TrackedRP);
		if (Attempt.bDisableDepthBounds && Copy.Info.pDepthStencilState)
		{
			Copy.DepthStencil.depthBoundsTestEnable = VK_FALSE;
		}
		if (Attempt.bStripDynDepthBounds && Copy.Info.pDynamicState)
		{
			Copy.DynamicStates.Remove(VK_DYNAMIC_STATE_DEPTH_BOUNDS);
			if (Copy.DynamicStates.Num() > 0)
			{
				Copy.DynamicState.dynamicStateCount = uint32(Copy.DynamicStates.Num());
				Copy.DynamicState.pDynamicStates = Copy.DynamicStates.GetData();
			}
			else
			{
				Copy.Info.pDynamicState = nullptr;
			}
		}
		if (Attempt.bDisableOptionalRasterMsaa)
		{
			if (Copy.Info.pRasterizationState)
			{
				Copy.Rasterization.depthClampEnable = VK_FALSE;
			}
			if (Copy.Info.pMultisampleState)
			{
				Copy.Multisample.alphaToOneEnable = VK_FALSE;
				Copy.Multisample.sampleShadingEnable = VK_FALSE;
			}
		}
		if (Attempt.bStripAllDualSrc && Copy.Info.pColorBlendState)
		{
			for (VkPipelineColorBlendAttachmentState& Att : Copy.BlendAttachments)
			{
				Att.srcColorBlendFactor = DowngradeDualSrcBlendFactor(Att.srcColorBlendFactor);
				Att.dstColorBlendFactor = DowngradeDualSrcBlendFactor(Att.dstColorBlendFactor);
				Att.srcAlphaBlendFactor = DowngradeDualSrcBlendFactor(Att.srcAlphaBlendFactor);
				Att.dstAlphaBlendFactor = DowngradeDualSrcBlendFactor(Att.dstAlphaBlendFactor);
			}
		}

		VkPipeline Candidate = VK_NULL_HANDLE;
		const VkResult Res = GOrigCreateGraphicsPipelines(Device, Attempt.Cache, 1, &Copy.Info, Allocator, &Candidate);
		if (Res == VK_SUCCESS && Candidate != VK_NULL_HANDLE)
		{
			OutPipeline = Candidate;
			EmitDiagLine(FString::Printf(TEXT("MOBILE_VULKAN_PSO_RECOVERED: strategy=%s pipeline=0x%llx"), Attempt.Name, uint64(Candidate)));
			return true;
		}
		if (Candidate != VK_NULL_HANDLE && GOrigDestroyPipeline)
		{
			GOrigDestroyPipeline(Device, Candidate, Allocator);
		}
	}
	return false;
}

VKAPI_ATTR VkResult VKAPI_CALL Hook_vkCreateShaderModule(
	VkDevice Device,
	const VkShaderModuleCreateInfo* pCreateInfo,
	const VkAllocationCallbacks* pAllocator,
	VkShaderModule* pShaderModule)
{
	bool bPreSanitizedNonQualcomm = false;
	TArray<uint32> PreSanitizedWords;
	VkShaderModuleCreateInfo EffectiveCreateInfo{};
	const VkShaderModuleCreateInfo* CreateInfoToUse = pCreateInfo;
	if (pCreateInfo && pCreateInfo->pCode && pCreateInfo->codeSize >= 20u && (pCreateInfo->codeSize % 4u) == 0u &&
		GRHIVendorId != uint32(EGpuVendorId::Qualcomm))
	{
		const uint32 WordCount = uint32(pCreateInfo->codeSize) / 4u;
		if (MobileVulkanSpirvFix::HasConflictingSampleMaskInAndOut(pCreateInfo->pCode, size_t(WordCount)) &&
			MobileVulkanSpirvFix::SanitizeAdrenoSampleMaskSpirv(pCreateInfo->pCode, size_t(WordCount), false, PreSanitizedWords) &&
			PreSanitizedWords.Num() >= 5)
		{
			EffectiveCreateInfo = *pCreateInfo;
			EffectiveCreateInfo.codeSize = size_t(PreSanitizedWords.Num()) * sizeof(uint32);
			EffectiveCreateInfo.pCode = PreSanitizedWords.GetData();
			CreateInfoToUse = &EffectiveCreateInfo;
			bPreSanitizedNonQualcomm = true;
		}
	}

	VkResult Res = GOrigCreateShaderModule(Device, CreateInfoToUse, pAllocator, pShaderModule);
	if (Res != VK_SUCCESS && bPreSanitizedNonQualcomm)
	{
		bPreSanitizedNonQualcomm = false;
		Res = GOrigCreateShaderModule(Device, pCreateInfo, pAllocator, pShaderModule);
	}
	if (Res == VK_SUCCESS && pCreateInfo && pShaderModule && *pShaderModule != VK_NULL_HANDLE)
	{
		static const bool bFullDiag = FParse::Param(FCommandLine::Get(), TEXT("VotVMobileDiagnostics"));
		bool bConflicting = false;
		TArray<uint32> ConflictingWords;
		uint32 Crc = 0;
		if (pCreateInfo->pCode && pCreateInfo->codeSize >= 20u && (pCreateInfo->codeSize % 4u) == 0u)
		{
			const uint32 WordCount = uint32(pCreateInfo->codeSize) / 4u;
			if (!bPreSanitizedNonQualcomm &&
				MobileVulkanSpirvFix::HasConflictingSampleMaskInAndOut(pCreateInfo->pCode, size_t(WordCount)))
			{
				bConflicting = true;
				Crc = FCrc::MemCrc32(pCreateInfo->pCode, int32(pCreateInfo->codeSize));
				ConflictingWords.Append(pCreateInfo->pCode, int32(WordCount));
				UE_LOG(LogTemp, Display, TEXT("MOBILE_VULKAN_SMASK_DETECTED: mod=0x%llx size=%u crc=0x%08x"),
					uint64(*pShaderModule), uint32(pCreateInfo->codeSize), Crc);
			}
			else if (bPreSanitizedNonQualcomm)
			{
				__android_log_print(ANDROID_LOG_INFO, "VotVVulkan",
					"MOBILE_VULKAN_SMASK_PRESANITIZED: vendor=0x%x origSize=%u newSize=%u",
					GRHIVendorId, uint32(pCreateInfo->codeSize), uint32(EffectiveCreateInfo.codeSize));
			}
		}
		if (bConflicting || bFullDiag)
		{
			FTrackedShaderModule Info;
			Info.CodeSize = uint32(pCreateInfo->codeSize);
			Info.Crc32 = (Crc != 0 || !pCreateInfo->pCode || Info.CodeSize == 0)
				? Crc : FCrc::MemCrc32(pCreateInfo->pCode, int32(Info.CodeSize));
			Info.bHasConflictingSampleMask = bConflicting;
			Info.ConflictingSpirvWords = MoveTemp(ConflictingWords);
			if (bFullDiag && pCreateInfo->pCode && Info.CodeSize > 0)
			{
				ScanSpirvCapabilities(pCreateInfo->pCode, pCreateInfo->codeSize, Info.Capabilities);
			}
			FScopeLock Lock(&GVulkanDiagMutex);
			GTrackedShaders.Add(uint64(*pShaderModule), MoveTemp(Info));
		}
	}
	return Res;
}

VKAPI_ATTR void VKAPI_CALL Hook_vkDestroyShaderModule(
	VkDevice Device,
	VkShaderModule ShaderModule,
	const VkAllocationCallbacks* pAllocator)
{
	VkShaderModule DerivedStrip = VK_NULL_HANDLE;
	VkShaderModule DerivedKeep = VK_NULL_HANDLE;
	if (ShaderModule != VK_NULL_HANDLE)
	{
		FScopeLock Lock(&GVulkanDiagMutex);
		if (FTrackedShaderModule* Existing = GTrackedShaders.Find(uint64(ShaderModule)))
		{
			DerivedStrip = Existing->FixedModuleStripOut;
			DerivedKeep = Existing->FixedModuleKeepOut;
		}
		GTrackedShaders.Remove(uint64(ShaderModule));
	}
	if (DerivedStrip != VK_NULL_HANDLE)
	{
		GOrigDestroyShaderModule(Device, DerivedStrip, pAllocator);
	}
	if (DerivedKeep != VK_NULL_HANDLE)
	{
		GOrigDestroyShaderModule(Device, DerivedKeep, pAllocator);
	}
	GOrigDestroyShaderModule(Device, ShaderModule, pAllocator);
}

VKAPI_ATTR VkResult VKAPI_CALL Hook_vkCreateDescriptorSetLayout(
	VkDevice Device,
	const VkDescriptorSetLayoutCreateInfo* pCreateInfo,
	const VkAllocationCallbacks* pAllocator,
	VkDescriptorSetLayout* pSetLayout)
{
	const VkResult Res = GOrigCreateDescriptorSetLayout(Device, pCreateInfo, pAllocator, pSetLayout);
	if (Res == VK_SUCCESS && pCreateInfo && pSetLayout && *pSetLayout != VK_NULL_HANDLE)
	{
		FTrackedSetLayout Info;
		Info.BindingCount = pCreateInfo->bindingCount;
		for (uint32 i = 0; i < pCreateInfo->bindingCount && pCreateInfo->pBindings; ++i)
		{
			const VkDescriptorSetLayoutBinding& B = pCreateInfo->pBindings[i];
			Info.StageFlags |= B.stageFlags;
			switch (B.descriptorType)
			{
			case VK_DESCRIPTOR_TYPE_SAMPLER:
			case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER:
			case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
			case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER:
				++Info.SampledOrCombined;
				break;
			case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:
			case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC:
				++Info.UniformBuffers;
				break;
			case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:
			case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER:
			case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:
			case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC:
				++Info.StorageResources;
				break;
			case VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT:
				++Info.InputAttachments;
				break;
			default:
				break;
			}
		}
		FScopeLock Lock(&GVulkanDiagMutex);
		GTrackedSetLayouts.Add(uint64(*pSetLayout), MoveTemp(Info));
	}
	return Res;
}

VKAPI_ATTR void VKAPI_CALL Hook_vkDestroyDescriptorSetLayout(
	VkDevice Device,
	VkDescriptorSetLayout DescriptorSetLayout,
	const VkAllocationCallbacks* pAllocator)
{
	if (DescriptorSetLayout != VK_NULL_HANDLE)
	{
		FScopeLock Lock(&GVulkanDiagMutex);
		GTrackedSetLayouts.Remove(uint64(DescriptorSetLayout));
	}
	GOrigDestroyDescriptorSetLayout(Device, DescriptorSetLayout, pAllocator);
}

VKAPI_ATTR VkResult VKAPI_CALL Hook_vkCreatePipelineLayout(
	VkDevice Device,
	const VkPipelineLayoutCreateInfo* pCreateInfo,
	const VkAllocationCallbacks* pAllocator,
	VkPipelineLayout* pPipelineLayout)
{
	const VkResult Res = GOrigCreatePipelineLayout(Device, pCreateInfo, pAllocator, pPipelineLayout);
	if (Res == VK_SUCCESS && pCreateInfo && pPipelineLayout && *pPipelineLayout != VK_NULL_HANDLE)
	{
		FTrackedPipelineLayout Info;
		for (uint32 i = 0; i < pCreateInfo->setLayoutCount && pCreateInfo->pSetLayouts; ++i)
		{
			Info.SetLayoutHandles.Add(uint64(pCreateInfo->pSetLayouts[i]));
		}
		Info.PushConstantRangeCount = pCreateInfo->pushConstantRangeCount;
		for (uint32 i = 0; i < pCreateInfo->pushConstantRangeCount && pCreateInfo->pPushConstantRanges; ++i)
		{
			const VkPushConstantRange& Range = pCreateInfo->pPushConstantRanges[i];
			Info.PushConstantBytes = FMath::Max(Info.PushConstantBytes, Range.offset + Range.size);
		}
		FScopeLock Lock(&GVulkanDiagMutex);
		GTrackedPipelineLayouts.Add(uint64(*pPipelineLayout), MoveTemp(Info));
	}
	return Res;
}

VKAPI_ATTR void VKAPI_CALL Hook_vkDestroyPipelineLayout(
	VkDevice Device,
	VkPipelineLayout PipelineLayout,
	const VkAllocationCallbacks* pAllocator)
{
	if (PipelineLayout != VK_NULL_HANDLE)
	{
		FScopeLock Lock(&GVulkanDiagMutex);
		GTrackedPipelineLayouts.Remove(uint64(PipelineLayout));
	}
	GOrigDestroyPipelineLayout(Device, PipelineLayout, pAllocator);
}

VKAPI_ATTR VkResult VKAPI_CALL Hook_vkCreateRenderPass(
	VkDevice Device,
	const VkRenderPassCreateInfo* pCreateInfo,
	const VkAllocationCallbacks* pAllocator,
	VkRenderPass* pRenderPass)
{
	const VkResult Res = GOrigCreateRenderPass(Device, pCreateInfo, pAllocator, pRenderPass);
	if (Res == VK_SUCCESS && pCreateInfo && pRenderPass && *pRenderPass != VK_NULL_HANDLE)
	{
		FTrackedRenderPass Info;
		for (uint32 a = 0; a < pCreateInfo->attachmentCount && pCreateInfo->pAttachments; ++a)
		{
			Info.AttachmentFormats.Add(uint32(pCreateInfo->pAttachments[a].format));
			Info.AttachmentSamples.Add(uint32(pCreateInfo->pAttachments[a].samples));
		}
		for (uint32 s = 0; s < pCreateInfo->subpassCount && pCreateInfo->pSubpasses; ++s)
		{
			const VkSubpassDescription& Sub = pCreateInfo->pSubpasses[s];
			FTrackedSubpass TrackedSub;
			for (uint32 c = 0; c < Sub.colorAttachmentCount && Sub.pColorAttachments; ++c)
			{
				TrackedSub.ColorAttachmentIndices.Add(Sub.pColorAttachments[c].attachment);
			}
			TrackedSub.InputAttachmentCount = Sub.inputAttachmentCount;
			if (Sub.pDepthStencilAttachment)
			{
				TrackedSub.DepthAttachmentIndex = Sub.pDepthStencilAttachment->attachment;
			}
			Info.Subpasses.Add(MoveTemp(TrackedSub));
		}
		FScopeLock Lock(&GVulkanDiagMutex);
		GTrackedRenderPasses.Add(uint64(*pRenderPass), MoveTemp(Info));
	}
	return Res;
}

VKAPI_ATTR void VKAPI_CALL Hook_vkDestroyRenderPass(
	VkDevice Device,
	VkRenderPass RenderPass,
	const VkAllocationCallbacks* pAllocator)
{
	if (RenderPass != VK_NULL_HANDLE)
	{
		FScopeLock Lock(&GVulkanDiagMutex);
		GTrackedRenderPasses.Remove(uint64(RenderPass));
	}
	GOrigDestroyRenderPass(Device, RenderPass, pAllocator);
}

VKAPI_ATTR VkResult VKAPI_CALL Hook_vkCreateGraphicsPipelines(
	VkDevice Device,
	VkPipelineCache PipelineCache,
	uint32 CreateInfoCount,
	const VkGraphicsPipelineCreateInfo* pCreateInfos,
	const VkAllocationCallbacks* pAllocator,
	VkPipeline* pPipelines)
{
	if (!GOrigCreateGraphicsPipelines || !pCreateInfos || !pPipelines || CreateInfoCount == 0)
	{
		return GOrigCreateGraphicsPipelines
			? GOrigCreateGraphicsPipelines(Device, PipelineCache, CreateInfoCount, pCreateInfos, pAllocator, pPipelines)
			: VK_ERROR_INITIALIZATION_FAILED;
	}

	TArray<FSanitizedGraphicsPipeline, TInlineAllocator<2>> Sanitized;
	TArray<VkGraphicsPipelineCreateInfo, TInlineAllocator<2>> EffectiveInfos;
	TArray<FTrackedRenderPass, TInlineAllocator<2>> RPSnapshots;
	TArray<bool, TInlineAllocator<2>> HasRPSnapshot;
	TArray<FTrackedPipelineLayout, TInlineAllocator<2>> LayoutSnapshots;
	TArray<bool, TInlineAllocator<2>> HasLayoutSnapshot;

	Sanitized.SetNum(CreateInfoCount);
	EffectiveInfos.SetNum(CreateInfoCount);
	RPSnapshots.SetNum(CreateInfoCount);
	HasRPSnapshot.Init(false, CreateInfoCount);
	LayoutSnapshots.SetNum(CreateInfoCount);
	HasLayoutSnapshot.Init(false, CreateInfoCount);

	{
		FScopeLock Lock(&GVulkanDiagMutex);
		for (uint32 i = 0; i < CreateInfoCount; ++i)
		{
			if (const FTrackedRenderPass* FoundRP = GTrackedRenderPasses.Find(uint64(pCreateInfos[i].renderPass)))
			{
				RPSnapshots[i] = *FoundRP;
				HasRPSnapshot[i] = true;
			}
			if (const FTrackedPipelineLayout* FoundLayout = GTrackedPipelineLayouts.Find(uint64(pCreateInfos[i].layout)))
			{
				LayoutSnapshots[i] = *FoundLayout;
				HasLayoutSnapshot[i] = true;
			}
		}
	}

	for (uint32 i = 0; i < CreateInfoCount; ++i)
	{
		Sanitized[i].InitFrom(pCreateInfos[i], HasRPSnapshot[i] ? &RPSnapshots[i] : nullptr);
		EffectiveInfos[i] = Sanitized[i].Info;
		if (Sanitized[i].bModified)
		{
			static int32 LoggedSanitizations = 0;
			if (++LoggedSanitizations <= 16)
			{
				UE_LOG(LogTemp, Warning, TEXT("MOBILE_VULKAN_PSO_SANITIZED[%u]: %s"), i, *Sanitized[i].SanitizationNotes);
			}
		}
		pPipelines[i] = VK_NULL_HANDLE;
	}

	VkResult Res = GOrigCreateGraphicsPipelines(Device, PipelineCache, CreateInfoCount, EffectiveInfos.GetData(), pAllocator, pPipelines);

	bool bAllValid = (Res == VK_SUCCESS);
	if (bAllValid)
	{
		for (uint32 i = 0; i < CreateInfoCount; ++i)
		{
			if (pPipelines[i] == VK_NULL_HANDLE)
			{
				bAllValid = false;
				Res = VK_ERROR_INITIALIZATION_FAILED;
				break;
			}
		}
	}

	if (bAllValid)
	{
		return VK_SUCCESS;
	}

	// Clean up any partial pipelines before per-item diagnostic logging and safe recovery.
	for (uint32 i = 0; i < CreateInfoCount; ++i)
	{
		if (pPipelines[i] != VK_NULL_HANDLE && GOrigDestroyPipeline)
		{
			GOrigDestroyPipeline(Device, pPipelines[i], pAllocator);
		}
		pPipelines[i] = VK_NULL_HANDLE;
	}

	bool bRecoveredAll = true;
	for (uint32 i = 0; i < CreateInfoCount; ++i)
	{
		const FTrackedRenderPass* RP = HasRPSnapshot[i] ? &RPSnapshots[i] : nullptr;
		const FTrackedPipelineLayout* PL = HasLayoutSnapshot[i] ? &LayoutSnapshots[i] : nullptr;
		LogFailedGraphicsPipeline(i, Res, PipelineCache, EffectiveInfos[i], RP, PL);

		VkPipeline Recovered = VK_NULL_HANDLE;
		if (!TryRecoverSinglePipeline(Device, PipelineCache, EffectiveInfos[i], RP, pAllocator, Recovered))
		{
			bRecoveredAll = false;
		}
		else
		{
			pPipelines[i] = Recovered;
		}
	}

	if (bRecoveredAll)
	{
		return VK_SUCCESS;
	}

	for (uint32 i = 0; i < CreateInfoCount; ++i)
	{
		if (pPipelines[i] != VK_NULL_HANDLE && GOrigDestroyPipeline)
		{
			GOrigDestroyPipeline(Device, pPipelines[i], pAllocator);
		}
		pPipelines[i] = VK_NULL_HANDLE;
	}

	EmitDiagLine(FString::Printf(TEXT("MOBILE_VULKAN_PSO_UNRECOVERED: returning VkResult=%d (%s)"), int32(Res), VkResultToString(Res)));
	return Res;
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL Hook_vkGetDeviceProcAddr(VkDevice Device, const char* pName)
{
	if (pName)
	{
		if (FCStringAnsi::Strcmp(pName, "vkCreateGraphicsPipelines") == 0)
		{
			return reinterpret_cast<PFN_vkVoidFunction>(&Hook_vkCreateGraphicsPipelines);
		}
		if (FCStringAnsi::Strcmp(pName, "vkCreateShaderModule") == 0)
		{
			return reinterpret_cast<PFN_vkVoidFunction>(&Hook_vkCreateShaderModule);
		}
		if (FCStringAnsi::Strcmp(pName, "vkDestroyShaderModule") == 0)
		{
			return reinterpret_cast<PFN_vkVoidFunction>(&Hook_vkDestroyShaderModule);
		}
		if (FCStringAnsi::Strcmp(pName, "vkCreateDescriptorSetLayout") == 0)
		{
			return reinterpret_cast<PFN_vkVoidFunction>(&Hook_vkCreateDescriptorSetLayout);
		}
		if (FCStringAnsi::Strcmp(pName, "vkDestroyDescriptorSetLayout") == 0)
		{
			return reinterpret_cast<PFN_vkVoidFunction>(&Hook_vkDestroyDescriptorSetLayout);
		}
		if (FCStringAnsi::Strcmp(pName, "vkCreatePipelineLayout") == 0)
		{
			return reinterpret_cast<PFN_vkVoidFunction>(&Hook_vkCreatePipelineLayout);
		}
		if (FCStringAnsi::Strcmp(pName, "vkDestroyPipelineLayout") == 0)
		{
			return reinterpret_cast<PFN_vkVoidFunction>(&Hook_vkDestroyPipelineLayout);
		}
		if (FCStringAnsi::Strcmp(pName, "vkCreateRenderPass") == 0)
		{
			return reinterpret_cast<PFN_vkVoidFunction>(&Hook_vkCreateRenderPass);
		}
		if (FCStringAnsi::Strcmp(pName, "vkDestroyRenderPass") == 0)
		{
			return reinterpret_cast<PFN_vkVoidFunction>(&Hook_vkDestroyRenderPass);
		}
	}
	return GOrigGetDeviceProcAddr ? GOrigGetDeviceProcAddr(Device, pName) : nullptr;
}
} // namespace

void InstallMobileVulkanPsoDiag()
{
	if (!FApp::CanEverRender() || !GDynamicRHI)
	{
		return;
	}
	if (FCString::Stricmp(GDynamicRHI->GetName(), TEXT("Vulkan")) != 0)
	{
		return;
	}

	FScopeLock Lock(&GVulkanDiagMutex);
	if (GVulkanDiagInstalled)
	{
		return;
	}
	if (!VulkanDynamicAPI::vkCreateGraphicsPipelines)
	{
		UE_LOG(LogTemp, Warning, TEXT("MOBILE_VULKAN_PSO_DIAG_SKIPPED: vkCreateGraphicsPipelines is null"));
		return;
	}

	GOrigGetDeviceProcAddr = VulkanDynamicAPI::vkGetDeviceProcAddr;
	GOrigCreateShaderModule = VulkanDynamicAPI::vkCreateShaderModule;
	GOrigDestroyShaderModule = VulkanDynamicAPI::vkDestroyShaderModule;
	GOrigCreateDescriptorSetLayout = VulkanDynamicAPI::vkCreateDescriptorSetLayout;
	GOrigDestroyDescriptorSetLayout = VulkanDynamicAPI::vkDestroyDescriptorSetLayout;
	GOrigCreatePipelineLayout = VulkanDynamicAPI::vkCreatePipelineLayout;
	GOrigDestroyPipelineLayout = VulkanDynamicAPI::vkDestroyPipelineLayout;
	GOrigCreateRenderPass = VulkanDynamicAPI::vkCreateRenderPass;
	GOrigDestroyRenderPass = VulkanDynamicAPI::vkDestroyRenderPass;
	GOrigCreateGraphicsPipelines = VulkanDynamicAPI::vkCreateGraphicsPipelines;
	GOrigDestroyPipeline = VulkanDynamicAPI::vkDestroyPipeline;

	if (GOrigGetDeviceProcAddr)
	{
		VulkanDynamicAPI::vkGetDeviceProcAddr = &Hook_vkGetDeviceProcAddr;
	}
	if (GOrigCreateShaderModule && GOrigDestroyShaderModule)
	{
		VulkanDynamicAPI::vkCreateShaderModule = &Hook_vkCreateShaderModule;
		VulkanDynamicAPI::vkDestroyShaderModule = &Hook_vkDestroyShaderModule;
	}
	if (GOrigCreateDescriptorSetLayout && GOrigDestroyDescriptorSetLayout &&
		FParse::Param(FCommandLine::Get(), TEXT("VotVMobileDiagnostics")))
	{
		VulkanDynamicAPI::vkCreateDescriptorSetLayout = &Hook_vkCreateDescriptorSetLayout;
		VulkanDynamicAPI::vkDestroyDescriptorSetLayout = &Hook_vkDestroyDescriptorSetLayout;
	}
	if (GOrigCreatePipelineLayout && GOrigDestroyPipelineLayout &&
		FParse::Param(FCommandLine::Get(), TEXT("VotVMobileDiagnostics")))
	{
		VulkanDynamicAPI::vkCreatePipelineLayout = &Hook_vkCreatePipelineLayout;
		VulkanDynamicAPI::vkDestroyPipelineLayout = &Hook_vkDestroyPipelineLayout;
	}
	if (GOrigCreateRenderPass && GOrigDestroyRenderPass &&
		FParse::Param(FCommandLine::Get(), TEXT("VotVMobileDiagnostics")))
	{
		VulkanDynamicAPI::vkCreateRenderPass = &Hook_vkCreateRenderPass;
		VulkanDynamicAPI::vkDestroyRenderPass = &Hook_vkDestroyRenderPass;
	}
	VulkanDynamicAPI::vkCreateGraphicsPipelines = &Hook_vkCreateGraphicsPipelines;
	if (VulkanDynamicAPI::vkCmdPipelineBarrier)
	{
		GOrigCmdPipelineBarrier = VulkanDynamicAPI::vkCmdPipelineBarrier;
		VulkanDynamicAPI::vkCmdPipelineBarrier = &Hook_vkCmdPipelineBarrier;
		if (VulkanDynamicAPI::vkBeginCommandBuffer && VulkanDynamicAPI::vkEndCommandBuffer &&
			VulkanDynamicAPI::vkResetCommandBuffer && VulkanDynamicAPI::vkFreeCommandBuffers)
		{
			GOrigBeginCommandBuffer = VulkanDynamicAPI::vkBeginCommandBuffer;
			GOrigEndCommandBuffer = VulkanDynamicAPI::vkEndCommandBuffer;
			GOrigResetCommandBuffer = VulkanDynamicAPI::vkResetCommandBuffer;
			GOrigFreeCommandBuffers = VulkanDynamicAPI::vkFreeCommandBuffers;
			VulkanDynamicAPI::vkBeginCommandBuffer = &Hook_vkBeginCommandBuffer;
			VulkanDynamicAPI::vkEndCommandBuffer = &Hook_vkEndCommandBuffer;
			VulkanDynamicAPI::vkResetCommandBuffer = &Hook_vkResetCommandBuffer;
			VulkanDynamicAPI::vkFreeCommandBuffers = &Hook_vkFreeCommandBuffers;
		}
		if (VulkanDynamicAPI::vkCreateImage && VulkanDynamicAPI::vkDestroyImage)
		{
			GOrigCreateImage = VulkanDynamicAPI::vkCreateImage;
			GOrigDestroyImage = VulkanDynamicAPI::vkDestroyImage;
			VulkanDynamicAPI::vkCreateImage = &Hook_vkCreateImage;
			VulkanDynamicAPI::vkDestroyImage = &Hook_vkDestroyImage;
		}
		if (VulkanDynamicAPI::vkGetSwapchainImagesKHR && VulkanDynamicAPI::vkDestroySwapchainKHR)
		{
			GOrigGetSwapchainImagesKHR = VulkanDynamicAPI::vkGetSwapchainImagesKHR;
			GOrigDestroySwapchainKHR = VulkanDynamicAPI::vkDestroySwapchainKHR;
			VulkanDynamicAPI::vkGetSwapchainImagesKHR = &Hook_vkGetSwapchainImagesKHR;
			VulkanDynamicAPI::vkDestroySwapchainKHR = &Hook_vkDestroySwapchainKHR;
		}
		__android_log_write(ANDROID_LOG_INFO, "VotVVulkan", "MOBILE_VULKAN_NULL_IMAGE_GUARD_INSTALLED");
	}
	if (VulkanDynamicAPI::vkAcquireNextImageKHR)
	{
		GOrigAcquireNextImageKHR = VulkanDynamicAPI::vkAcquireNextImageKHR;
		VulkanDynamicAPI::vkAcquireNextImageKHR = &Hook_vkAcquireNextImageKHR;
		__android_log_write(ANDROID_LOG_INFO, "VotVVulkan", "MOBILE_VULKAN_SWAPCHAIN_ACQUIRE_GUARD_INSTALLED");
	}
	GVulkanDiagInstalled = true;

	UE_LOG(LogTemp, Display, TEXT("MOBILE_VULKAN_PSO_DIAG_INSTALLED: hooked VulkanDynamicAPI (featureLevel=%d)"), int32(GMaxRHIFeatureLevel));
}

void ShutdownMobileVulkanPsoDiag()
{
	FScopeLock Lock(&GVulkanDiagMutex);
	if (!GVulkanDiagInstalled)
	{
		return;
	}

	if (VulkanDynamicAPI::vkCreateGraphicsPipelines == &Hook_vkCreateGraphicsPipelines)
	{
		VulkanDynamicAPI::vkCreateGraphicsPipelines = GOrigCreateGraphicsPipelines;
	}
	if (VulkanDynamicAPI::vkCmdPipelineBarrier == &Hook_vkCmdPipelineBarrier)
	{
		VulkanDynamicAPI::vkCmdPipelineBarrier = GOrigCmdPipelineBarrier;
	}
	if (VulkanDynamicAPI::vkBeginCommandBuffer == &Hook_vkBeginCommandBuffer)
	{
		VulkanDynamicAPI::vkBeginCommandBuffer = GOrigBeginCommandBuffer;
	}
	if (VulkanDynamicAPI::vkEndCommandBuffer == &Hook_vkEndCommandBuffer)
	{
		VulkanDynamicAPI::vkEndCommandBuffer = GOrigEndCommandBuffer;
	}
	if (VulkanDynamicAPI::vkResetCommandBuffer == &Hook_vkResetCommandBuffer)
	{
		VulkanDynamicAPI::vkResetCommandBuffer = GOrigResetCommandBuffer;
	}
	if (VulkanDynamicAPI::vkFreeCommandBuffers == &Hook_vkFreeCommandBuffers)
	{
		VulkanDynamicAPI::vkFreeCommandBuffers = GOrigFreeCommandBuffers;
	}
	if (VulkanDynamicAPI::vkCreateImage == &Hook_vkCreateImage)
	{
		VulkanDynamicAPI::vkCreateImage = GOrigCreateImage;
	}
	if (VulkanDynamicAPI::vkDestroyImage == &Hook_vkDestroyImage)
	{
		VulkanDynamicAPI::vkDestroyImage = GOrigDestroyImage;
	}
	if (VulkanDynamicAPI::vkGetSwapchainImagesKHR == &Hook_vkGetSwapchainImagesKHR)
	{
		VulkanDynamicAPI::vkGetSwapchainImagesKHR = GOrigGetSwapchainImagesKHR;
	}
	if (VulkanDynamicAPI::vkDestroySwapchainKHR == &Hook_vkDestroySwapchainKHR)
	{
		VulkanDynamicAPI::vkDestroySwapchainKHR = GOrigDestroySwapchainKHR;
	}
	if (VulkanDynamicAPI::vkAcquireNextImageKHR == &Hook_vkAcquireNextImageKHR)
	{
		VulkanDynamicAPI::vkAcquireNextImageKHR = GOrigAcquireNextImageKHR;
	}
	if (VulkanDynamicAPI::vkCreateRenderPass == &Hook_vkCreateRenderPass)
	{
		VulkanDynamicAPI::vkCreateRenderPass = GOrigCreateRenderPass;
	}
	if (VulkanDynamicAPI::vkDestroyRenderPass == &Hook_vkDestroyRenderPass)
	{
		VulkanDynamicAPI::vkDestroyRenderPass = GOrigDestroyRenderPass;
	}
	if (VulkanDynamicAPI::vkCreatePipelineLayout == &Hook_vkCreatePipelineLayout)
	{
		VulkanDynamicAPI::vkCreatePipelineLayout = GOrigCreatePipelineLayout;
	}
	if (VulkanDynamicAPI::vkDestroyPipelineLayout == &Hook_vkDestroyPipelineLayout)
	{
		VulkanDynamicAPI::vkDestroyPipelineLayout = GOrigDestroyPipelineLayout;
	}
	if (VulkanDynamicAPI::vkCreateDescriptorSetLayout == &Hook_vkCreateDescriptorSetLayout)
	{
		VulkanDynamicAPI::vkCreateDescriptorSetLayout = GOrigCreateDescriptorSetLayout;
	}
	if (VulkanDynamicAPI::vkDestroyDescriptorSetLayout == &Hook_vkDestroyDescriptorSetLayout)
	{
		VulkanDynamicAPI::vkDestroyDescriptorSetLayout = GOrigDestroyDescriptorSetLayout;
	}
	if (VulkanDynamicAPI::vkCreateShaderModule == &Hook_vkCreateShaderModule)
	{
		VulkanDynamicAPI::vkCreateShaderModule = GOrigCreateShaderModule;
	}
	if (VulkanDynamicAPI::vkDestroyShaderModule == &Hook_vkDestroyShaderModule)
	{
		VulkanDynamicAPI::vkDestroyShaderModule = GOrigDestroyShaderModule;
	}
	if (VulkanDynamicAPI::vkGetDeviceProcAddr == &Hook_vkGetDeviceProcAddr)
	{
		VulkanDynamicAPI::vkGetDeviceProcAddr = GOrigGetDeviceProcAddr;
	}

	{
		FWriteScopeLock BarrierLock(GBarrierStateLock);
		GEndedCmdBuffers.Empty();
		GDeadImages.Empty();
		GSwapchainImages.Empty();
	}
	GTrackedShaders.Empty();
	GTrackedSetLayouts.Empty();
	GTrackedPipelineLayouts.Empty();
	GTrackedRenderPasses.Empty();
	GVulkanDiagInstalled = false;
}

#else

void InstallMobileVulkanPsoDiag() {}
void ShutdownMobileVulkanPsoDiag() {}

#endif
