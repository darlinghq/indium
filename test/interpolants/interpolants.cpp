// Copyright (C) 2026 Lubos Dolezel

#include "../air-fragment-test.hpp"
#include "../air-authored-test.hpp"
#include "interpolant.h"
#include "quad1.h"
#include "quad2.h"
#include "quad3.h"
#include "quad4.h"

#include <cmath>
#include <sstream>

namespace {

constexpr size_t side = 8;

// The selected pixel is wholly inside the first triangle. The fixture has w = 1, 2, 3 there,
// and reverses the order of the screen-space y coordinate in its clip-space vertex values.
float varying(float x, float y, size_t component, bool perspective) {
	float b = x / side;
	float c = 1 - y / side;
	float a = 1 - b - c;
	if (perspective) {
		b /= 2;
		c /= 3;
		float total = a + b + c;
		b /= total;
		c /= total;
	}
	return component == 0 ? b : c;
}

void check(AirTest::Device& gpu, const std::shared_ptr<Indium::Library>& library,
	const std::shared_ptr<Indium::Function>& vertex, const std::string& name, bool perspective, bool vector, bool half, size_t samples) {
	auto pixels = AirTest::draw(gpu, vertex, library->newFunction(name), side, side, samples,
		Indium::PrimitiveType::TriangleStrip, 4, [](auto&) {});
	constexpr size_t x = 1, y = 6;
	auto got = pixels[y * side + x];
	auto value = [&](float dx, float dy, size_t c) {
		float result = varying(x + dx, y + dy, c, perspective);
		return half ? static_cast<float>(static_cast<_Float16>(result)) : result;
	};
	std::array<float, 4> expected { value(0.5f, 0.5f, 0), value(0.5f, 0.5f, vector), value(0.25f, 0.75f, 0), value(0.5f, 0.5f, vector) };
	if (samples == 4) {
		// Vulkan standard 4x sample locations in framebuffer coordinates. Resolve averages the four evaluations.
		constexpr std::array<std::array<float, 2>, 4> positions { {
			{ 0.375f, 0.125f }, { 0.875f, 0.375f }, { 0.125f, 0.625f }, { 0.625f, 0.875f },
		} };
		expected[3] = 0;
		for (auto position: positions) expected[3] += value(position[0], position[1], vector) / 4;
	}
	auto tolerance = half ? 0.001f : 0.0002f;
	for (size_t c = 0; c < got.size(); ++c) {
		// In a function that runs for each sample, the fragment covers that sample only, so the centroid may also be
		// the sample's position (NVIDIA): the resolved value is then that of the sample interpolation.
		if (c == 1 && samples == 4 && std::abs(got[c] - expected[3]) < tolerance) continue;
		if (!(std::abs(got[c] - expected[c]) < tolerance)) {
			std::fprintf(stderr, "%s at %zu samples, operation %zu: got %g, expected %g\n", name.c_str(), samples, c, got[c], expected[c]);
			throw std::runtime_error("interpolation readback differs");
		}
	}
	std::printf("PASS %s at %zu samples\n", name.c_str(), samples);
}

void checkOffsets(AirTest::Device& gpu, const std::shared_ptr<Indium::Library>& vertices, size_t samples) {
	for (bool perspective: { false, true }) {
		for (float dx: { 0.f, 0.5f, 0.9375f }) {
			for (float dy: { 0.f, 0.5f, 0.9375f }) {
				auto number = [](float offset) { return offset == 0 ? "0.0" : offset == 0.5f ? "0.5" : "0.9375"; };
				std::string intrinsic = perspective ? "air.interpolate_offset_perspective.v4f32" : "air.interpolate_offset_no_perspective.v4f32";
				std::ostringstream air;
				air << "declare <4 x float> @" << intrinsic << "(ptr addrspace(1), <2 x float>)\n"
					<< "define <4 x float> @offset(ptr addrspace(1) %v) {\n"
					<< "  %p = call <4 x float> @" << intrinsic << "(ptr addrspace(1) %v, <2 x float> <float "
					<< number(dx) << ", float " << number(dy) << ">)\n"
					<< "  ret <4 x float> %p\n}\n"
					<< "!air.fragment = !{!0}\n!0 = !{ptr @offset, !1, !2}\n!1 = !{!3}\n!2 = !{!4}\n"
					<< "!3 = !{!\"air.render_target\", i32 0, i32 0, !\"air.arg_type_name\", !\"float4\"}\n"
					<< "!4 = !{i32 0, !\"air.fragment_input\", !\"generated(1vDv4_f)\", !\"air.interpolation_function\", !\"air."
					<< (perspective ? "perspective" : "no_perspective")
					<< "\", !\"air.arg_type_name\", !\"float4\", !\"air.arg_name\", !\"v\"}\n";
				auto fragment = AirTest::authoredLibrary(gpu.device, air.str(), Iridium::AIR::Function::Type::Fragment, { "offset" });
				auto pixels = AirTest::draw(gpu, vertices->newFunction("vs"), fragment->newFunction("offset"), side, side, samples,
					Indium::PrimitiveType::TriangleStrip, 4, [](auto&) {});
				constexpr size_t x = 1, y = 6;
				auto pixel = pixels[y * side + x];
				if (!(std::abs(pixel[0] - varying(x + dx, y + dy, 0, perspective)) < 0.0002f)
					|| !(std::abs(pixel[1] - varying(x + dx, y + dy, 1, perspective)) < 0.0002f)) {
					std::fprintf(stderr, "interpolant offset (%g,%g), perspective %d, samples %zu: got (%g,%g)\n",
						dx, dy, perspective, samples, pixel[0], pixel[1]);
					throw std::runtime_error("interpolation offset readback differs");
				}
			}
		}
	}
	std::printf("PASS offsets 0, 0.5 and 15/16 in x and y at %zu samples\n", samples);
}

void checkCentroid(AirTest::Device& gpu, const std::shared_ptr<Indium::Library>& vertices) {
	constexpr char source[] = R"AIR(
declare <4 x float> @air.interpolate_centroid_no_perspective.v4f32(ptr addrspace(1))
define <4 x float> @centroid(ptr addrspace(1) %v) {
  %color = call <4 x float> @air.interpolate_centroid_no_perspective.v4f32(ptr addrspace(1) %v)
  ret <4 x float> %color
}
!air.fragment = !{!0}
!0 = !{ptr @centroid, !1, !2}
!1 = !{!3}
!2 = !{!4}
!3 = !{!"air.render_target", i32 0, i32 0, !"air.arg_type_name", !"float4"}
!4 = !{i32 0, !"air.fragment_input", !"generated(1vDv4_f)", !"air.interpolation_function", !"air.no_perspective", !"air.arg_type_name", !"float4", !"air.arg_name", !"v"}
)AIR";
	auto fragment = AirTest::authoredLibrary(gpu.device, source, Iridium::AIR::Function::Type::Fragment, { "centroid" });
	auto pixels = AirTest::draw(gpu, vertices->newFunction("vs"), fragment->newFunction("centroid"), side, side, 4,
		Indium::PrimitiveType::Triangle, 3, [](auto& encoder) { encoder.setViewport({ 0, 0.375, side, side, 0, 1 }); });
	// One standard sample is covered at (2, 2), and the center is outside the triangle.
	// Recover the interpolated color from its quarter of the resolved output.
	auto pixel = pixels[2 * side + 2];
	float x = pixel[0] * 4 + 3;
	float y = pixel[1] * 4 + 3;
	if (pixel[3] != -0.5f || !(x >= 2.0f / side && x <= 3.0f / side)
		|| !(y >= 1.0f - 2.625f / side && y <= 1.0f - 1.625f / side) || !(x + y <= 1.0001f)) {
		std::fprintf(stderr, "centroid at the edge: coverage channel %g, varying (%g,%g)\n", pixel[3], x, y);
		throw std::runtime_error("centroid lies outside the covered part of the pixel");
	}
	std::puts("PASS centroid of a partly covered pixel lies inside the triangle");
}

}

int main() {
	return AirTest::run([](AirTest::Device& gpu) {
		auto library = gpu.library(interpolant_metallib, interpolant_metallib_len);
		const std::array<std::pair<const void*, size_t>, 4> quadShaders { {
			{ quad1_spv, quad1_spv_len }, { quad2_spv, quad2_spv_len },
			{ quad3_spv, quad3_spv_len }, { quad4_spv, quad4_spv_len },
		} };
		for (size_t samples: { 1u, 4u }) {
			for (bool half: { false, true }) {
				for (size_t width = 1; width <= 4; ++width) {
					std::string type = half ? "half" : "float";
					if (width > 1) type += std::to_string(width);
					auto vertex = library->newFunction("vs");
					if (type != "float4") {
						// MSL requires T in interpolant<T, P> to match the vertex output exactly.
						// Use the fixture's clip positions and component values with the required output type.
						Indium::LibraryReflection reflection;
						auto& info = reflection.functions["main"];
						info.functionType = Indium::FunctionType::Vertex;
						auto mangled = std::string(half ? "Dh" : "f");
						if (width > 1) mangled = "Dv" + std::to_string(width) + "_" + mangled;
						info.stageInterface.push_back({ "v", mangled, 0 });
						const auto& [bytes, size] = quadShaders[width - 1];
						auto quad = gpu.device->newLibrary(bytes, size, reflection);
						if (!quad) throw std::runtime_error("matching vertex shader could not be loaded");
						vertex = quad->newFunction("main");
					}
					for (bool perspective: { false, true }) {
						auto name = "p_" + type + (perspective ? "_perspective" : "_no_perspective");
						check(gpu, library, vertex, name, perspective, width > 1, half, samples);
					}
				}
			}
			checkOffsets(gpu, library, samples);
		}
		checkCentroid(gpu, library);
	});
}
