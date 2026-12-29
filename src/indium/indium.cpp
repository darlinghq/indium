#include <indium/init.hpp>
#include <indium/instance.private.hpp>
#include <indium/device.private.hpp>
#include <indium/dynamic-vk.hpp>

#include <iridium/iridium.hpp>

#include <atomic>
#include <unordered_set>
#include <mutex>
#include <vector>

#include <cstring>
#include <string_view>

#include <iostream>

VkInstance Indium::globalInstance = VK_NULL_HANDLE;

class Indium::VulkanInstanceLifetime {
public:
	~VulkanInstanceLifetime();
	VkDebugUtilsMessengerEXT debugMessenger = VK_NULL_HANDLE;
};

namespace {
	struct InstanceOwner {
		std::mutex mutex;
		std::shared_ptr<Indium::VulkanInstanceLifetime> lifetime;
		bool started = false;
	};

	InstanceOwner& instanceOwner() {
		// Metal uses explicit image teardown, whose order relative to C++ static
		// destructors is platform-dependent.
		static auto* owner = new InstanceOwner;
		return *owner;
	}
}

std::shared_ptr<Indium::VulkanInstanceLifetime> Indium::retainVulkanInstance() {
	auto& owner = instanceOwner();
	std::lock_guard lock(owner.mutex);
	return owner.lifetime;
}

// Dispatch entry points can be present without permission to use the extension.
static std::atomic<bool> debugUtilsEnabled { false };

bool Indium::debugLabelsEnabled() {
	return debugUtilsEnabled.load(std::memory_order_relaxed);
}

static volatile int noOptOut;

static VKAPI_ATTR VkBool32 VKAPI_CALL debugCallback(VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT type, const VkDebugUtilsMessengerCallbackDataEXT* callbackData, void* userData) {
	std::cerr << "Validation message: " << callbackData->pMessage << std::endl;

	if ((severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) != 0) {
		// convenient breakpoint
		noOptOut = 1;
	}

	return VK_FALSE;
};

void Indium::init(const char** additionalExtensions, size_t additionalExtensionCount, bool enableValidation) {
	auto& owner = instanceOwner();
	{
		std::lock_guard lock(owner.mutex);
		// The dynamic dispatch tables cache entry points for a single instance.
		if (owner.started) {
			return;
		}
		owner.started = true;
	}

	auto lifetime = std::make_shared<VulkanInstanceLifetime>();
	if (!Iridium::init()) {
		return;
	}

	if (!DynamicVK::init()) {
		return;
	}

	std::unordered_set<const char*, std::hash<std::string_view>, std::equal_to<std::string_view>> extensionSet {
		VK_KHR_SURFACE_EXTENSION_NAME,
	};

	if (enableValidation) {
		uint32_t count;
		std::vector<VkLayerProperties> layerProps;
		DynamicVK::vkEnumerateInstanceLayerProperties(&count, nullptr);
		layerProps.resize(count);
		DynamicVK::vkEnumerateInstanceLayerProperties(&count, layerProps.data());

		bool foundValidationLayer = false;
		for (const auto& prop: layerProps) {
			if (strcmp(prop.layerName, "VK_LAYER_KHRONOS_validation") == 0) {
				foundValidationLayer = true;
				break;
			}
		}

		if (!foundValidationLayer) {
			std::cerr << "Validation layer requested but not available. Ignoring..." << std::endl;
			enableValidation = false;
		}
	}

	if (enableValidation) {
		extensionSet.insert(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
	}

	// Window system surfaces, for presenting to a native window (see IndiumKit::createXlibSurface
	// and createWaylandSurface). They are optional: a loader without them only loses direct presentation.
	{
		uint32_t count = 0;
		std::vector<VkExtensionProperties> available;
		DynamicVK::vkEnumerateInstanceExtensionProperties(nullptr, &count, nullptr);
		available.resize(count);
		DynamicVK::vkEnumerateInstanceExtensionProperties(nullptr, &count, available.data());
		available.resize(count);

		// VK_EXT_swapchain_colorspace is required for a surface to advertise the PQ and HLG color
		// spaces; without it a swapchain can only use sRGB even on an HDR display.
		for (const char* name: { "VK_KHR_xlib_surface", "VK_KHR_wayland_surface",
		                         VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME }) {
			for (const auto& prop: available) {
				if (strcmp(prop.extensionName, name) == 0) {
					extensionSet.insert(name);
					break;
				}
			}
		}
	}

	for (size_t i = 0; i < additionalExtensionCount; ++i) {
		extensionSet.insert(additionalExtensions[i]);
	}

	std::vector<const char*> extensions(extensionSet.begin(), extensionSet.end());
	std::vector<const char*> layers;

	if (enableValidation) {
		layers.push_back("VK_LAYER_KHRONOS_validation");
	}

	VkApplicationInfo appInfo {};
	appInfo.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	appInfo.pApplicationName = "Indium";
	appInfo.applicationVersion = VK_MAKE_VERSION(1, 0, 0);
	appInfo.pEngineName = "Indium";
	appInfo.engineVersion = VK_MAKE_VERSION(1, 0, 0);
	appInfo.apiVersion = VK_API_VERSION_1_3;

	VkInstanceCreateInfo createInfo {};
	createInfo.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	createInfo.enabledExtensionCount = extensions.size();
	createInfo.ppEnabledExtensionNames = extensions.data();
	createInfo.pApplicationInfo = &appInfo;
	createInfo.enabledLayerCount = layers.size();
	createInfo.ppEnabledLayerNames = layers.data();

	VkValidationFeaturesEXT valFeat {};
	std::vector<VkValidationFeatureEnableEXT> valFeatures {
		VK_VALIDATION_FEATURE_ENABLE_DEBUG_PRINTF_EXT,
	};
	valFeat.sType = VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT;
	valFeat.enabledValidationFeatureCount = valFeatures.size();
	valFeat.pEnabledValidationFeatures = valFeatures.data();

	if (enableValidation) {
		createInfo.pNext = &valFeat;
	}

	auto result = DynamicVK::vkCreateInstance(&createInfo, nullptr, &globalInstance);
	if (result != VK_SUCCESS) {
		// TODO: maybe warn?
		return;
	}

	if (!DynamicVK::eagerlyResolveRequired()) {
		// TODO: maybe warn?
		return;
	}

	debugUtilsEnabled.store(extensionSet.count(VK_EXT_DEBUG_UTILS_EXTENSION_NAME) != 0, std::memory_order_relaxed);
	if (enableValidation && debugLabelsEnabled() && DynamicVK::vkCreateDebugUtilsMessengerEXT) {
		VkDebugUtilsMessengerCreateInfoEXT debugCreateInfo {};
		debugCreateInfo.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
		debugCreateInfo.messageSeverity = /* VK_DEBUG_UTILS_MESSAGE_SEVERITY_VERBOSE_BIT_EXT | */ VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
		debugCreateInfo.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
		debugCreateInfo.pfnUserCallback = debugCallback;

		if (DynamicVK::vkCreateDebugUtilsMessengerEXT(globalInstance, &debugCreateInfo, nullptr, &lifetime->debugMessenger) != VK_SUCCESS) {
			// TODO: maybe warn?
		}
	}

	{
		std::lock_guard lock(owner.mutex);
		owner.lifetime = lifetime;
	}
	initGlobalDeviceList();
};

void Indium::finit() {
	std::shared_ptr<VulkanInstanceLifetime> lifetime;
	{
		auto& owner = instanceOwner();
		std::lock_guard lock(owner.mutex);
		lifetime = std::move(owner.lifetime);
	}
	if (!lifetime) {
		return;
	}
	finitGlobalDeviceList();
	// Live devices and native surfaces retain the instance until their own
	// Vulkan teardown finishes.
};

Indium::VulkanInstanceLifetime::~VulkanInstanceLifetime() {
	if (debugMessenger && debugLabelsEnabled() && DynamicVK::vkDestroyDebugUtilsMessengerEXT) {
		DynamicVK::vkDestroyDebugUtilsMessengerEXT(globalInstance, debugMessenger, nullptr);
	}

	debugUtilsEnabled.store(false, std::memory_order_relaxed);

	// finit() is reached from a destructor at process exit whether or not init()
	// ever ran, so globalInstance is still VK_NULL_HANDLE when init() bailed.
	// Calling vkDestroyInstance on it is an invalid Vulkan call, and now that
	// resolve() reports "not available" instead of dereferencing null, it would
	// throw a std::runtime_error from a destructor and take the process down with
	// std::terminate. There is nothing to destroy in that case, so say so.
	if (globalInstance != VK_NULL_HANDLE) {
		DynamicVK::vkDestroyInstance(globalInstance, nullptr);
		globalInstance = VK_NULL_HANDLE;
	}

	DynamicVK::finit();

	Iridium::finit();
};
