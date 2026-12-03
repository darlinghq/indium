// Copyright (C) 2026 Darling Developers
//
// The memory type each storage mode is allocated from, on memory type layouts that Vulkan's
// ordering rule allows: a type whose properties are a subset of another's comes first.
//
// Fake devices: the layouts of real drivers, written as the tables they report. Provenance of each:
//  - "hk" and "lvp": captured with vulkaninfo on an Apple M1 (Honeykrisp-derived driver, Mesa 26.3.0-devel)
//    and on lavapipe;
//  - "tu", "radv", "anv", "v3dv": reconstructed from the Mesa source (main, December 2026), not captured from a
//    device: tu_device.cc (tu_physical_device_init, the memory.types table), radv_physical_device.c
//    (the memory_types block), anv i915/anv_device.c (anv_i915_physical_device_init_memory_types),
//    v3dv_device.c (init_memory). tu lists the cached types only when the kernel reports them.

#include <indium/memory-type.private.hpp>

#include <cstdio>
#include <string>

namespace {

constexpr VkMemoryPropertyFlags local = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
constexpr VkMemoryPropertyFlags visible = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
constexpr VkMemoryPropertyFlags coherent = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
constexpr VkMemoryPropertyFlags cached = VK_MEMORY_PROPERTY_HOST_CACHED_BIT;

VkPhysicalDeviceMemoryProperties layout(std::initializer_list<VkMemoryPropertyFlags> types) {
	VkPhysicalDeviceMemoryProperties properties {};
	for (auto flags: types) {
		properties.memoryTypes[properties.memoryTypeCount++].propertyFlags = flags;
	}
	return properties;
}

unsigned failures = 0;

void expect(const char* what, size_t got, size_t want) {
	bool ok = got == want;
	std::printf("%s %s: %zd (expected %zd)\n", ok ? "PASS" : "FAIL", what, static_cast<ssize_t>(got), static_cast<ssize_t>(want));
	failures += !ok;
}

}

// What each storage mode gets on a device: the index chooseMemoryType returns for a resource that may use every
// type, or SIZE_MAX.
struct Expectation {
	const char* device;
	VkPhysicalDeviceMemoryProperties memory;
	size_t privateType, shared, managed;
};

int main() {
	using Indium::StorageMode;
	using Indium::chooseMemoryType;
	using Indium::CPUCacheMode;
	constexpr auto DefaultCache = CPUCacheMode::DefaultCache;
	constexpr auto WriteCombined = CPUCacheMode::WriteCombined;

	const VkMemoryPropertyFlags wc = local | visible | coherent;
	const VkMemoryPropertyFlags wb = local | visible | coherent | cached;

	const Expectation devices[] = {
		// captured. The cached type comes first: nothing to change.
		{ "hk (captured)", layout({ wb, wc }), 0, 0, 0 },
		{ "lvp (captured)", layout({ wb }), 0, 0, 0 },
		// reconstructed. The uncached type comes first and its cached twin follows: the twin is taken.
		{ "tu, kernel with cached-coherent memory", layout({ wc, wb }), 0, 1, 1 },
		// tu on x86 hosts, which also list cached memory without coherency: Shared needs coherent memory, and
		// Managed takes the coherent twin as well, since the type it replaces is coherent
		{ "tu, cached-coherent and cached-incoherent", layout({ wc, wb, local | visible | cached }), 0, 1, 1 },
		// tu on a kernel that reports no cached memory type: nothing to take
		{ "tu, uncached only", layout({ wc }), 0, 0, 0 },
		// tu with only the incoherent cached type: Shared keeps the coherent one
		{ "tu, cached-incoherent only", layout({ wc, local | visible | cached }), 0, 0, 0 },
		// discrete GPUs: the first host-visible type is system memory, never device memory (BAR), and stays
		{ "radv, discrete", layout({ local, local, visible | coherent, wc, wc, visible | coherent | cached, visible | coherent | cached }), 0, 2, 2 },
		{ "anv, discrete (i915)", layout({ local, visible | coherent | cached, wc }), 0, 1, 1 },
		// integrated GPUs with a last-level cache share the layout of tu: uncached first, then cached
		{ "anv, integrated with LLC", layout({ local, wc, wb }), 0, 2, 2 },
		// integrated, no LLC: cached memory is not coherent, so Shared keeps the coherent one and Managed too
		{ "anv, integrated without LLC", layout({ wc, local | visible | cached }), 0, 0, 0 },
		{ "v3dv", layout({ wc }), 0, 0, 0 },
	};
	for (const auto& device: devices) {
		std::string name = device.device;
		expect((name + ": private").c_str(), chooseMemoryType(device.memory, 0xff, StorageMode::Private, DefaultCache), device.privateType);
		expect((name + ": shared").c_str(), chooseMemoryType(device.memory, 0xff, StorageMode::Shared, DefaultCache), device.shared);
		expect((name + ": managed").c_str(), chooseMemoryType(device.memory, 0xff, StorageMode::Managed, DefaultCache), device.managed);
	}
	// a resource that cannot use the cached twin keeps the first type it may use
	expect("tu, resource limited to the uncached type", chooseMemoryType(layout({ wc, wb }), 0x1, StorageMode::Shared, DefaultCache), 0);
	// a write-combined request keeps the uncached type where the default request takes the cached twin
	const auto tu = layout({ wc, wb });
	expect("tu, shared, write-combined", chooseMemoryType(tu, 0xff, StorageMode::Shared, WriteCombined), 0);
	expect("tu, managed, write-combined", chooseMemoryType(tu, 0xff, StorageMode::Managed, WriteCombined), 0);
	expect("tu, shared, default cache", chooseMemoryType(tu, 0xff, StorageMode::Shared, DefaultCache), 1);
	expect("tu, managed, default cache", chooseMemoryType(tu, 0xff, StorageMode::Managed, DefaultCache), 1);

	// A discrete GPU that lists system memory without any property first, then device memory, then
	// host memory, then BAR memory.
	auto discrete = layout({ 0, local, visible | coherent, visible | coherent | cached, local | visible | coherent });
	expect("discrete, private", chooseMemoryType(discrete, 0x1f, StorageMode::Private, DefaultCache), 1);
	expect("discrete, memoryless", chooseMemoryType(discrete, 0x1f, StorageMode::Memoryless, DefaultCache), 1);
	expect("discrete, shared", chooseMemoryType(discrete, 0x1f, StorageMode::Shared, DefaultCache), 2);
	expect("discrete, managed", chooseMemoryType(discrete, 0x1f, StorageMode::Managed, DefaultCache), 2);
	// a resource that cannot live in device memory still gets the first type it may use
	expect("discrete, private without device memory", chooseMemoryType(discrete, 0x01, StorageMode::Private, DefaultCache), 0);
	// Managed does not need coherent memory, Shared does
	auto incoherent = layout({ local, visible | cached });
	expect("incoherent, managed", chooseMemoryType(incoherent, 0x3, StorageMode::Managed, DefaultCache), 1);
	expect("incoherent, shared", chooseMemoryType(incoherent, 0x3, StorageMode::Shared, DefaultCache), static_cast<size_t>(SIZE_MAX));

	return failures ? 1 : 0;
}
