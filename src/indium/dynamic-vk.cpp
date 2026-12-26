#include <indium/dynamic-vk.hpp>
#include <cstdio>

#ifdef DARLING
	#include <elfcalls.h>
	extern "C" struct elf_calls* _elfcalls;

	// Darling's package tooling (elfdep) reads this section to list the library in the package's dependencies.
	__attribute__((used, section("__TEXT,__elfoptional"))) static const char hostLibrarySoname[] = "libvulkan.so.1";
#endif

static void* libraryHandle = NULL;
PFN_vkGetInstanceProcAddr Indium::DynamicVK::vkGetInstanceProcAddr = NULL;
int (*Indium::DynamicVK::mallocTrim)(size_t) = NULL;
PFN_vkCreateInstance Indium::DynamicVK::vkCreateInstance = NULL;
PFN_vkEnumerateInstanceLayerProperties Indium::DynamicVK::vkEnumerateInstanceLayerProperties = NULL;
PFN_vkEnumerateInstanceExtensionProperties Indium::DynamicVK::vkEnumerateInstanceExtensionProperties = NULL;

#define DYNAMICVK_FUNCTION_DEF(_name) \
	Indium::DynamicVK::DynamicFunction<PFN_ ## _name> Indium::DynamicVK::_name(#_name);

INDIUM_DYNAMICVK_FUNCTION_FOREACH(DYNAMICVK_FUNCTION_DEF)

Indium::DynamicVK::DynamicFunction<VkResult (*)(VkInstance, const void*, const VkAllocationCallbacks*, VkSurfaceKHR*)> Indium::DynamicVK::vkCreateXlibSurfaceKHR("vkCreateXlibSurfaceKHR");
Indium::DynamicVK::DynamicFunction<VkResult (*)(VkInstance, const void*, const VkAllocationCallbacks*, VkSurfaceKHR*)> Indium::DynamicVK::vkCreateWaylandSurfaceKHR("vkCreateWaylandSurfaceKHR");
Indium::DynamicVK::DynamicFunction<VkBool32 (*)(VkPhysicalDevice, uint32_t, void*, unsigned long)> Indium::DynamicVK::vkGetPhysicalDeviceXlibPresentationSupportKHR("vkGetPhysicalDeviceXlibPresentationSupportKHR");
Indium::DynamicVK::DynamicFunction<VkBool32 (*)(VkPhysicalDevice, uint32_t, void*)> Indium::DynamicVK::vkGetPhysicalDeviceWaylandPresentationSupportKHR("vkGetPhysicalDeviceWaylandPresentationSupportKHR");

// these functions may be invoked during exit (by destructors for global variables like `Indium::globalDeviceList`).
// trying to resolve them during exit may cause segfaults, so let's resolve them eagerly at initialization-time instead.
static Indium::DynamicVK::DynamicFunctionBase* const eagerlyResolvedFunctions[] = {
	&Indium::DynamicVK::vkDestroyCommandPool,
	&Indium::DynamicVK::vkDestroySemaphore,
	&Indium::DynamicVK::vkDestroyDevice,
};

#ifdef DARLING
	#define DLSYM _elfcalls->dlsym
	#define DLCLOSE _elfcalls->dlclose
	#define DLERROR _elfcalls->dlerror
#else
	#define DLSYM dlsym
	#define DLCLOSE dlclose
	#define DLERROR dlerror
#endif

bool Indium::DynamicVK::init() {
	if (libraryHandle) {
		return true;
	}
#ifdef DARLING
	libraryHandle = _elfcalls->dlopen("libvulkan.so.1");
#else
	libraryHandle = dlopen("libvulkan.so.1", RTLD_LAZY);
#endif

	if (!libraryHandle) {
		const char* err = DLERROR();
		bool hasErr = err && err[0] != '\0';
		fprintf(stderr, "Indium: failed to load libvulkan.so.1%s%s; Metal devices will be unavailable\n",
			hasErr ? ": " : "", hasErr ? err : "");
		return false;
	}

	auto failMissing = [](const char* sym) {
		fprintf(stderr, "Indium: libvulkan.so.1 is missing %s; Metal devices will be unavailable\n", sym);
		finit();
		return false;
	};

	vkGetInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(DLSYM(libraryHandle, "vkGetInstanceProcAddr"));

	if (!vkGetInstanceProcAddr) {
		return failMissing("vkGetInstanceProcAddr");
	}

	// looked up through the loader, which depends on the C library
	mallocTrim = reinterpret_cast<int (*)(size_t)>(DLSYM(libraryHandle, "malloc_trim"));

	vkCreateInstance = reinterpret_cast<PFN_vkCreateInstance>(vkGetInstanceProcAddr(NULL, "vkCreateInstance"));

	if (!vkCreateInstance) {
		return failMissing("vkCreateInstance");
	}

	vkEnumerateInstanceLayerProperties = reinterpret_cast<PFN_vkEnumerateInstanceLayerProperties>(vkGetInstanceProcAddr(NULL, "vkEnumerateInstanceLayerProperties"));

	if (!vkEnumerateInstanceLayerProperties) {
		return failMissing("vkEnumerateInstanceLayerProperties");
	}

	vkEnumerateInstanceExtensionProperties = reinterpret_cast<PFN_vkEnumerateInstanceExtensionProperties>(vkGetInstanceProcAddr(NULL, "vkEnumerateInstanceExtensionProperties"));

	if (!vkEnumerateInstanceExtensionProperties) {
		return failMissing("vkEnumerateInstanceExtensionProperties");
	}

	return true;
};

void Indium::DynamicVK::finit() {
	vkEnumerateInstanceExtensionProperties = NULL;
	vkEnumerateInstanceLayerProperties = NULL;
	vkCreateInstance = NULL;
	vkGetInstanceProcAddr = NULL;
	mallocTrim = NULL;
	if (libraryHandle) {
		DLCLOSE(libraryHandle);
		libraryHandle = NULL;
	}
};

bool Indium::DynamicVK::eagerlyResolveRequired() {
	for (size_t i = 0; i < sizeof(eagerlyResolvedFunctions) / sizeof(*eagerlyResolvedFunctions); ++i) {
		if (!eagerlyResolvedFunctions[i]->resolve()) {
			// failed to resolve a required function
			return false;
		}
	}
	return true;
};
