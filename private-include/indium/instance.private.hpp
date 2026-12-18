#pragma once

#include <memory>
#include <vulkan/vulkan.h>

namespace Indium {
	class VulkanInstanceLifetime;

	extern VkInstance globalInstance;
	std::shared_ptr<VulkanInstanceLifetime> retainVulkanInstance();
};
