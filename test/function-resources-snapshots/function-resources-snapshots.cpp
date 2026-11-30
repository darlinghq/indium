// Copyright (C) 2026 Darling Developers
//
// What an encoder keeps of the bindings its draws and dispatches were made with (SavedFunctionResources):
//  - a draw made with the bindings of the one before copies nothing, also when the app set them again to what they were;
//  - a binding that now refers to another resource is copied by the next draw, whichever call changed it, and so is a
//    reset (`= {}`), and going back to an earlier resource;
//  - what an earlier draw used stays alive after a later binding replaced it, until the saved copies are gone.
// It needs no device. It also counts what a run of draws costs, with the copy per draw the encoders made before
// ("BENCH" lines, for comparing builds; those numbers are not checked, the copy counts are).

#include <indium/command-encoder.private.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <new>
#include <optional>
#include <vector>

namespace {

unsigned failures = 0;

void report(bool ok, const char* what) {
	std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
	failures += !ok;
}

std::atomic<unsigned long> heapAllocations { 0 };

}

void* operator new(size_t size) {
	++heapAllocations;
	if (void* memory = std::malloc(size)) {
		return memory;
	}
	throw std::bad_alloc();
}

void operator delete(void* memory) noexcept {
	std::free(memory);
}

void operator delete(void* memory, size_t) noexcept {
	std::free(memory);
}

namespace {

using namespace Indium;

// Objects that are only ever compared and counted, never used: `owner` is what keeps them alive, the address is
// what tells two apart.
struct Handles {
	std::vector<std::shared_ptr<int>> owners;
	std::vector<std::shared_ptr<int>> places;

	explicit Handles(size_t count) {
		for (size_t i = 0; i < count; ++i) {
			owners.push_back(std::make_shared<int>(0));
			places.push_back(owners.back());
		}
	}

	std::shared_ptr<Buffer> buffer(size_t i) { return { places[i], reinterpret_cast<Buffer*>(places[i].get()) }; }
	std::shared_ptr<Texture> texture(size_t i) { return { places[i], reinterpret_cast<Texture*>(places[i].get()) }; }
	std::shared_ptr<SamplerState> sampler(size_t i) { return { places[i], reinterpret_cast<SamplerState*>(places[i].get()) }; }
};

void testUnchangedBindings() {
	Handles h(8);
	FunctionResources resources;
	SavedFunctionResources saved;
	resources.setBuffer(h.buffer(0), 0, 0);
	resources.setTexture(h.texture(1), 0);
	resources.setSamplerState(h.sampler(2), std::nullopt, 0);

	report(saved.save(resources), "the first draw saves its bindings");
	for (int draw = 0; draw < 100; ++draw) {
		saved.save(resources);
	}
	report(saved.snapshotCount() == 1, "100 more draws with the same bindings save nothing");

	resources.setBuffer(h.buffer(0), 0, 0);
	resources.setBuffer(h.buffer(0), 256, 0);
	resources.setBufferOffset(512, 0);
	resources.setTexture(h.texture(1), 0);
	resources.setSamplerState(h.sampler(2), std::nullopt, 0);
	saved.save(resources);
	report(saved.snapshotCount() == 1, "setting the same resources again, or another buffer offset, saves nothing");
}

void testEachMutatorIsSeen() {
	Handles h(16);
	FunctionResources resources;
	SavedFunctionResources saved;
	resources.setBuffer(h.buffer(0), 0, 0);
	resources.setTexture(h.texture(1), 0);
	resources.setSamplerState(h.sampler(2), std::nullopt, 0);
	saved.save(resources);

	resources.setBuffer(h.buffer(3), 0, 0);
	report(saved.save(resources), "another buffer at an index is saved");
	resources.setBuffer(h.buffer(3), 0, 5);
	report(saved.save(resources), "a buffer at another index is saved");
	resources.setTexture(h.texture(4), 0);
	report(saved.save(resources), "another texture is saved");
	resources.setSamplerState(h.sampler(5), std::nullopt, 0);
	report(saved.save(resources), "another sampler state is saved");
}

void testBackToEarlierAndReset() {
	Handles h(4);
	FunctionResources resources;
	SavedFunctionResources saved;
	resources.setBuffer(h.buffer(0), 0, 0);
	saved.save(resources);
	resources.setBuffer(h.buffer(1), 0, 0);
	saved.save(resources);
	resources.setBuffer(h.buffer(0), 0, 0);
	saved.save(resources);
	report(saved.snapshotCount() == 3, "going back to the first buffer is saved again");

	resources = {};
	saved.save(resources);
	report(saved.snapshotCount() == 4, "a reset is saved");

	SavedFunctionResources empty;
	FunctionResources fresh;
	empty.save(fresh);
	fresh = {};
	empty.save(fresh);
	report(empty.snapshotCount() == 2, "a reset of bindings that were empty before is saved too");

	Handles aliases(2);
	FunctionResources viaAlias;
	SavedFunctionResources aliasSaved;
	viaAlias.setBuffer(aliases.buffer(0), 0, 0);
	aliasSaved.save(viaAlias);
	// the same address, kept alive by another owner
	viaAlias.setBuffer(std::shared_ptr<Buffer>(aliases.places[1], reinterpret_cast<Buffer*>(aliases.places[0].get())), 0, 0);
	report(aliasSaved.save(viaAlias), "the same address under another owner is saved");
}

void testKeptAlive() {
	std::weak_ptr<int> first;
	std::weak_ptr<int> second;
	auto saved = std::make_unique<SavedFunctionResources>();
	{
		Handles h(2);
		first = h.owners[0];
		second = h.owners[1];
		FunctionResources resources;
		resources.setBuffer(h.buffer(0), 0, 0);
		saved->save(resources);
		resources.setBuffer(h.buffer(1), 0, 0);
		saved->save(resources);
		resources.setBuffer(h.buffer(1), 128, 0);
		saved->save(resources);
	}
	report(!first.expired(), "a buffer a later draw replaced is alive while its draw is kept");
	report(!second.expired(), "the buffer of the last draws is alive");
	saved.reset();
	report(first.expired() && second.expired(), "nothing outlives the saved bindings");
}

struct Run {
	size_t snapshots;
	unsigned long allocations;
	double milliseconds;
};

// A draw that sets all of its bindings again, as an app that does not track its state does, and every tenth one
// binds another texture.
template<typename Save>
Run bench(size_t draws, Save&& save) {
	constexpr size_t bindings = 8;
	Handles h(bindings * 3 + 1 + 16);
	std::array<FunctionResources, 2> resources;
	auto before = heapAllocations.load();
	auto start = std::chrono::steady_clock::now();
	size_t snapshots = 0;
	for (size_t draw = 0; draw < draws; ++draw) {
		for (size_t stage = 0; stage < 2; ++stage) {
			for (size_t i = 0; i < bindings; ++i) {
				resources[stage].setBuffer(h.buffer(i), draw % 4 * 256, i);
				resources[stage].setSamplerState(h.sampler(bindings + i), std::nullopt, i);
			}
			for (size_t i = 0; i < bindings; ++i) {
				resources[stage].setTexture(h.texture(2 * bindings + 1 + (i == 0 ? (draw / 10) % 16 : i)), i);
			}
			snapshots += save(stage, resources[stage]);
		}
	}
	auto end = std::chrono::steady_clock::now();
	return { snapshots, heapAllocations.load() - before, std::chrono::duration<double, std::milli>(end - start).count() };
}

void testCost() {
	constexpr size_t draws = 20000;

	std::vector<FunctionResources> every;
	auto old = bench(draws, [&](size_t, const FunctionResources& resources) {
		every.push_back(resources);
		return 1;
	});
	every.clear();

	std::array<SavedFunctionResources, 2> saved;
	auto now = bench(draws, [&](size_t stage, const FunctionResources& resources) {
		return saved[stage].save(resources) ? 1 : 0;
	});

	std::printf("BENCH %zu draws, 2 stages, 8 buffers + 8 textures + 8 samplers each, rebound every draw, a texture swapped every 10th\n", draws);
	std::printf("BENCH one copy per draw and stage (before): %zu copies, %lu heap allocations, %.1f ms\n", old.snapshots, old.allocations, old.milliseconds);
	std::printf("BENCH SavedFunctionResources (after):       %zu copies, %lu heap allocations, %.1f ms\n", now.snapshots, now.allocations, now.milliseconds);

	report(old.snapshots == draws * 2, "the old policy copied for every draw and stage");
	report(now.snapshots == 2 * (draws / 10), "the new one copies once per change of texture");
}

}

int main() {
	testUnchangedBindings();
	testEachMutatorIsSeen();
	testBackToEarlierAndReset();
	testKeptAlive();
	testCost();
	std::printf("%u failure(s)\n", failures);
	return failures ? 1 : 0;
}
