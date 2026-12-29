// Copyright (C) 2026 Lubos Dolezel

#pragma once

#include "../air-authored-test.hpp"

#include <array>
#include <limits>
#include <sstream>
#include <type_traits>
#include <vector>

namespace {

struct AtomicTexture {
	const char* suffix;
	const char* airClass;
	const char* metalClass;
	Indium::TextureType type;
	const char* location;
	const char* coordinates;
};

constexpr const char* atomicOperations[] = {
	"exchange", "fetch_add", "fetch_sub", "fetch_and", "fetch_or", "fetch_xor", "fetch_min", "fetch_max", "compare_exchange_weak",
};

template<typename T>
void checkContention(AirTest::Device& gpu, const AtomicTexture& shape) {
	using namespace Indium;
	constexpr bool signedType = std::is_signed_v<T>;
	constexpr size_t threads = 16;
	const auto format = signedType ? PixelFormat::R32Sint : PixelFormat::R32Uint;
	TextureDescriptor desc {};
	desc.pixelFormat = format;
	desc.textureType = shape.type;
	desc.usage = TextureUsage::ShaderAtomic;
	desc.resourceOptions = ResourceOptions::StorageModeShared;
	auto backing = gpu.device->newBuffer(threads * sizeof(T), ResourceOptions::StorageModeShared);
	auto texture = shape.type == TextureType::eTextureBuffer
		? backing->newTexture(desc, 0, threads * sizeof(T)) : gpu.device->newTexture(desc);
	if (!texture) throw std::runtime_error("could not create atomic contention texture");

	std::ostringstream air;
	air << "target datalayout = \"e-p:64:64-p1:64:64-i64:64\"\n";
	const auto typeName = signedType ? "int" : "uint";
	std::vector<std::string> names;
	auto intrinsic = [&](const char* op) {
		return std::string("air.atomic_") + op + "_explicit_texture_" + shape.airClass + (signedType ? ".s.v4i32" : ".u.v4i32");
	};
	for (size_t op = 0; op < std::size(atomicOperations); ++op) {
		const bool compare = op == 8;
		const auto name = std::string("contend_") + atomicOperations[op];
		names.push_back(name);
		air << "declare " << (compare ? "i1" : "<4 x i32>") << " @" << intrinsic(atomicOperations[op])
			<< "(ptr addrspace(1), " << shape.coordinates << (compare ? ", ptr" : "")
			<< ", <4 x i32>, i32" << (compare ? ", i32" : "") << ", i32)\n"
			<< "define void @" << name << "(ptr addrspace(1) %image, ptr addrspace(1) %out, ptr addrspace(1) %in, i32 %id) {\n"
			<< "  %input = getelementptr i32, ptr addrspace(1) %in, i32 %id\n"
			<< "  %value = load i32, ptr addrspace(1) %input, align 4\n"
			<< "  %arg = insertelement <4 x i32> zeroinitializer, i32 %value, i32 0\n"
			<< "  %base = mul i32 %id, 2\n"
			<< "  %out0 = getelementptr i32, ptr addrspace(1) %out, i32 %base\n";
		if (compare) {
			air << "  %expected = alloca <4 x i32>, align 16\n"
				<< "  store <4 x i32> <i32 17, i32 0, i32 0, i32 0>, ptr %expected, align 16\n"
				<< "  %exchanged = call i1 @" << intrinsic(atomicOperations[op]) << "(ptr addrspace(1) %image, "
				<< shape.location << ", ptr %expected, <4 x i32> %arg, i32 3, i32 1, i32 3)\n"
				<< "  %old = load <4 x i32>, ptr %expected, align 16\n"
				<< "  %flag = zext i1 %exchanged to i32\n"
				<< "  %next = add i32 %base, 1\n"
				<< "  %out1 = getelementptr i32, ptr addrspace(1) %out, i32 %next\n"
				<< "  store i32 %flag, ptr addrspace(1) %out1, align 4\n";
		} else {
			air << "  %old = call <4 x i32> @" << intrinsic(atomicOperations[op])
				<< "(ptr addrspace(1) %image, " << shape.location << ", <4 x i32> %arg, i32 3, i32 3)\n";
		}
		air << "  %scalar = extractelement <4 x i32> %old, i32 0\n"
			<< "  store i32 %scalar, ptr addrspace(1) %out0, align 4\n"
			<< "  ret void\n}\n";
	}
	// A separate invocation stores then loads the texel with non-relaxed ordering.
	air << "declare void @" << intrinsic("store") << "(ptr addrspace(1), <4 x i32>, " << shape.coordinates << ", i32, i32)\n"
		<< "declare <4 x i32> @" << intrinsic("load") << "(ptr addrspace(1), " << shape.coordinates << ", i32, i32)\n"
		<< "define void @ordered(ptr addrspace(1) %image, ptr addrspace(1) %out, ptr addrspace(1) %in, i32 %id) {\n"
		<< "  call void @" << intrinsic("store") << "(ptr addrspace(1) %image, <4 x i32> <i32 123, i32 0, i32 0, i32 0>, "
		<< shape.location << ", i32 2, i32 3)\n"
		<< "  %value = call <4 x i32> @" << intrinsic("load") << "(ptr addrspace(1) %image, " << shape.location << ", i32 1, i32 3)\n"
		<< "  %scalar = extractelement <4 x i32> %value, i32 0\n"
		<< "  store i32 %scalar, ptr addrspace(1) %out, align 4\n"
		<< "  ret void\n}\n";
	names.emplace_back("ordered");
	air << "!air.kernel = !{";
	for (size_t n = 0; n < names.size(); ++n) air << (n ? ", !" : "!") << 6 + n;
	air << "}\n!0 = !{}\n!1 = !{!2, !3, !4, !5}\n"
		<< "!2 = !{i32 0, !\"air.texture\", !\"air.location_index\", i32 0, i32 1, !\"air.read_write\", !\"air.arg_type_name\", !\""
		<< shape.metalClass << "<" << typeName << ", read_write>\"}\n"
		<< "!3 = !{i32 1, !\"air.buffer\", !\"air.location_index\", i32 0, i32 1, !\"air.read_write\", !\"air.address_space\", i32 1, !\"air.arg_type_size\", i32 4, !\"air.arg_type_align_size\", i32 4, !\"air.arg_type_name\", !\"" << typeName << "\"}\n"
		<< "!4 = !{i32 2, !\"air.buffer\", !\"air.location_index\", i32 1, i32 1, !\"air.read\", !\"air.address_space\", i32 1, !\"air.arg_type_size\", i32 4, !\"air.arg_type_align_size\", i32 4, !\"air.arg_type_name\", !\"" << typeName << "\"}\n"
		<< "!5 = !{i32 3, !\"air.thread_position_in_grid\", !\"air.arg_type_name\", !\"uint\"}\n";
	for (size_t n = 0; n < names.size(); ++n) air << "!" << 6 + n << " = !{ptr @" << names[n] << ", !0, !1}\n";

	auto library = AirTest::authoredLibrary(gpu.device, air.str(), Iridium::AIR::Function::Type::Kernel, names,
		shape.type == TextureType::e2D ? (signedType ? "texture-orders-signed.spv" : "texture-orders.spv") : nullptr);
	auto input = gpu.device->newBuffer(threads * sizeof(T), ResourceOptions::StorageModeShared);
	auto output = gpu.device->newBuffer(2 * threads * sizeof(T), ResourceOptions::StorageModeShared);
	auto* in = static_cast<T*>(input->contents());
	auto* out = static_cast<T*>(output->contents());
	const auto region = Region::make2D(0, 0, 1, 1);
	auto dispatch = [&](size_t op, size_t width) {
		auto pipeline = gpu.device->newComputePipelineState(library->newFunction(names[op]));
		auto command = gpu.queue->commandBuffer();
		auto encoder = command->computeCommandEncoder();
		encoder->setComputePipelineState(pipeline);
		encoder->setBuffer(input, 0, 1);
		encoder->setBuffer(output, 0, 0);
		encoder->setTexture(texture, 0);
		encoder->dispatchThreadgroups({ 1, 1, 1 }, { width, 1, 1 });
		encoder->endEncoding();
		gpu.complete(command);
	};
	auto set = [&](T value) {
		if (shape.type == TextureType::eTextureBuffer) {
			std::memcpy(backing->contents(), &value, sizeof(value));
		} else {
			texture->replaceRegion(region, 0, 0, &value, sizeof(value), sizeof(value));
		}
	};
	auto get = [&]() {
		T value;
		if (shape.type == TextureType::eTextureBuffer) {
			std::memcpy(&value, backing->contents(), sizeof(value));
		} else {
			texture->getBytes(region, 0, 0, &value, sizeof(value), sizeof(value));
		}
		return value;
	};

	for (size_t op = 0; op < std::size(atomicOperations); ++op) {
		T initial = 17, final = 0;
		std::fill_n(in, threads, T { 3 });
		switch (op) {
			case 0:
			case 8:
				for (size_t lane = 0; lane < threads; ++lane) in[lane] = static_cast<T>(100 + lane);
				break;
			case 1: final = static_cast<T>(initial + 3 * threads); break;
			case 2: final = static_cast<T>(initial - 3 * threads); break;
			case 3:
				initial = static_cast<T>(~uint32_t(0));
				final = static_cast<T>(~((1u << threads) - 1));
				for (size_t lane = 0; lane < threads; ++lane) in[lane] = static_cast<T>(~(1u << lane));
				break;
			case 4:
			case 5:
				initial = 0;
				final = (1u << threads) - 1;
				for (size_t lane = 0; lane < threads; ++lane) in[lane] = T(1u << lane);
				break;
			case 6:
			case 7:
				initial = 17;
				for (size_t lane = 0; lane < threads; ++lane) {
					in[lane] = signedType ? static_cast<T>(-20 - int(lane)) : static_cast<T>(20 + lane);
				}
				final = op == 6 ? std::min(initial, *std::min_element(in, in + threads))
					: std::max(initial, *std::max_element(in, in + threads));
				break;
		}
		set(initial);
		dispatch(op, threads);
		T got = get();
		bool correct = got == final;
		if (op <= 2) {
			std::vector<T> seen;
			for (size_t lane = 0; lane < threads; ++lane) seen.push_back(out[lane * 2]);
			std::sort(seen.begin(), seen.end());
			if (op == 0) {
				std::vector<T> values(in, in + threads);
				values.push_back(initial);
				seen.push_back(got);
				std::sort(seen.begin(), seen.end());
				std::sort(values.begin(), values.end());
				correct = seen == values;
			} else {
				std::vector<T> expected;
				for (int lane = 0; lane < int(threads); ++lane) expected.push_back(static_cast<T>(int(initial) + (op == 1 ? 3 : -3) * lane));
				std::sort(expected.begin(), expected.end());
				correct = correct && seen == expected;
			}
		} else if (op == 8) {
			size_t winners = 0;
			correct = std::find(in, in + threads, got) != in + threads;
			for (size_t lane = 0; lane < threads; ++lane) {
				const bool won = out[lane * 2 + 1] == 1;
				winners += won;
				correct = correct && out[lane * 2 + 1] <= 1
					&& (won ? (out[lane * 2] == initial && in[lane] == got) : out[lane * 2] == got);
			}
			correct = correct && winners == 1;
		}
		if (!correct) {
			std::fprintf(stderr, "%s %s %s: got %lld, expected %lld\n", shape.suffix, typeName,
				atomicOperations[op], static_cast<long long>(got), static_cast<long long>(final));
			throw std::runtime_error("contended texture atomic readback differs");
		}
	}
	dispatch(std::size(atomicOperations), 1);
	if (get() != 123 || out[0] != 123) throw std::runtime_error("ordered texture load/store readback differs");
	std::printf("PASS %s %s: same-texel RMW operations, ordered load/store, compare-exchange success and failure\n",
		shape.suffix, typeName);
}

}
