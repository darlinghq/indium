// Copyright (C) 2026 Lubos Dolezel
//
// Times what a launch spends on libraries and pipelines, for the metallibs named on the command line:
// newLibrary (the translation, from Iridium or from the store), a compute pipeline state for every kernel
// and, with --render, a render pipeline state for every vertex function with a fragment function of the
// same suffix. Run it twice against one INDIUM_PIPELINE_CACHE_DIR to see the caches (the first run fills
// them, which also makes it a pre-warmer for the libraries of an application); with
// INDIUM_PIPELINE_CACHE_DIR=off for neither.
//
//   indium-translation-bench [--render] [--functions] <library.metallib>...

#include <indium/indium.hpp>
#include <indium/translation-store.private.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;

double millisecondsSince(Clock::time_point start) {
	return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

std::vector<uint8_t> readAll(const char* path) {
	std::vector<uint8_t> bytes;
	if (auto file = std::fopen(path, "rb")) {
		uint8_t buffer[65536];
		size_t count;
		while ((count = std::fread(buffer, 1, sizeof(buffer), file)) > 0) {
			bytes.insert(bytes.end(), buffer, buffer + count);
		}
		std::fclose(file);
	}
	return bytes;
}

}

int main(int argc, char** argv) {
	bool render = false, listFunctions = false;
	std::vector<const char*> paths;
	for (int i = 1; i < argc; ++i) {
		if (!std::strcmp(argv[i], "--render")) {
			render = true;
		} else if (!std::strcmp(argv[i], "--functions")) {
			listFunctions = true;
		} else {
			paths.push_back(argv[i]);
		}
	}
	if (paths.empty()) {
		std::printf("usage: %s [--render] [--functions] <library.metallib>...\n", argv[0]);
		return 2;
	}

	auto launch = Clock::now();
	Indium::init(nullptr, 0, false);
	auto device = Indium::createSystemDefaultDevice();
	if (!device) {
		std::printf("no device\n");
		return 77;
	}
	// the logical device and its pipeline cache are made lazily; do it outside the timed steps
	auto start = Clock::now();
	auto queue = device->newCommandQueue();
	std::printf("device %.3f ms\n", millisecondsSince(start));

	double libraryTotal = 0, computeTotal = 0, renderTotal = 0;
	size_t pipelines = 0;
	for (auto path: paths) {
		auto bytes = readAll(path);
		start = Clock::now();
		auto library = device->newLibrary(bytes.data(), bytes.size());
		double libraryMs = millisecondsSince(start);
		libraryTotal += libraryMs;
		if (!library) {
			std::printf("%s: cannot translate\n", path);
			continue;
		}
		auto names = library->functionNames();
		std::sort(names.begin(), names.end());
		std::printf("%s: %zu bytes, %zu functions, newLibrary %.3f ms\n", path, bytes.size(), names.size(), libraryMs);

		std::vector<std::shared_ptr<Indium::Function>> vertex, fragment;
		for (const auto& name: names) {
			auto function = library->newFunction(name);
			if (!function) {
				continue;
			}
			if (listFunctions) {
				std::printf("  %s (%d)\n", name.c_str(), static_cast<int>(function->functionType()));
			}
			if (function->functionType() == Indium::FunctionType::Kernel) {
				start = Clock::now();
				auto state = device->newComputePipelineState(function);
				double ms = millisecondsSince(start);
				computeTotal += ms;
				pipelines += state != nullptr;
			} else if (function->functionType() == Indium::FunctionType::Vertex) {
				vertex.push_back(function);
			} else if (function->functionType() == Indium::FunctionType::Fragment) {
				fragment.push_back(function);
			}
		}
		if (render) {
			for (const auto& v: vertex) {
				for (const auto& f: fragment) {
					auto suffix = [](const std::string& name) { auto at = name.find('_'); return at == std::string::npos ? name : name.substr(at + 1); };
					if (suffix(v->name()) != suffix(f->name())) {
						continue;
					}
					Indium::RenderPipelineDescriptor descriptor {};
					descriptor.vertexFunction = v;
					descriptor.fragmentFunction = f;
					descriptor.colorAttachments.emplace_back();
					descriptor.colorAttachments[0].pixelFormat = Indium::PixelFormat::RGBA8Unorm;
					start = Clock::now();
					auto state = device->newRenderPipelineState(descriptor);
					renderTotal += millisecondsSince(start);
					pipelines += state != nullptr;
				}
			}
		}
	}

	std::printf("newLibrary total %.3f ms, compute pipeline states %.3f ms, render pipeline states %.3f ms (%zu pipelines)\n", libraryTotal, computeTotal, renderTotal, pipelines);
	std::printf("total from init %.3f ms\n", millisecondsSince(launch));
	std::printf("%s\n", Indium::TranslationStore::shared().statsLine().c_str());
	return 0;
}
