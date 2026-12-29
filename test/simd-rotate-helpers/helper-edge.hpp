// Copyright (C) 2026 Lubos Dolezel

#pragma once

#include "../air-fragment-test.hpp"

inline std::vector<AirTest::Pixel> checkHelperEdge(AirTest::Device& gpu, const std::shared_ptr<Indium::Library>& library) {
	uint32_t zero = 0;
	auto counter = gpu.device->newBuffer(&zero, sizeof(zero), Indium::ResourceOptions::StorageModeShared);
	auto pixels = AirTest::draw(gpu, library->newFunction("vs"), library->newFunction("helpers"), 8, 8, 1,
		Indium::PrimitiveType::Triangle, 3, [&](auto& encoder) { encoder.setFragmentBuffer(counter, 0, 0); });
	size_t covered = 0;
	size_t sharesWithHelper = 0;
	for (const auto& pixel: pixels) {
		if (pixel[3] == -1) continue;
		++covered;
		if (pixel[1] != 0 || pixel[2] != 0) throw std::runtime_error("a covered pixel is a helper");
		if (pixel[0] > 0) ++sharesWithHelper;
	}
	const auto writes = *static_cast<const uint32_t*>(counter->contents());
	if (!covered || !sharesWithHelper || writes != 0) {
		std::fprintf(stderr, "%zu covered pixels, %zu reading helper values, counter %u\n", covered, sharesWithHelper, writes);
		throw std::runtime_error("helper edge readback differs");
	}
	std::printf("PASS helper queries, %zu covered pixels, %zu sharing a quad with a helper, zero helper writes\n",
		covered, sharesWithHelper);
	return pixels;
}
