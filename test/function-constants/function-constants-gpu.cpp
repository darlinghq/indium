// Copyright (C) 2026 Lubos Dolezel
//
// A function made with function constant values runs the shader with those values; the same library
// gives different results for different values; a constant that was not given a value is undefined;
// values that do not fit the function are refused; 16-bit constants (short, ushort, half) take their 2-byte values;
// vector constants take a value per component.
// Needs a Vulkan device (prints SKIP without one).

#include "function-constants.h"
#include "short-function-constants.h"
#include "vector-function-constants.h"

#include <indium/indium.hpp>

#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>

namespace {

unsigned failures = 0;

void check(bool ok, const char* what) {
	std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
	std::fflush(stdout);
	failures += !ok;
}

uint32_t bits(float value) {
	uint32_t result;
	std::memcpy(&result, &value, sizeof(result));
	return result;
}

constexpr size_t count = 8;

// Runs the kernel over `count` elements; `extra` may be null. Returns the first `size` floats of the output.
std::vector<float> run(const std::shared_ptr<Indium::Device>& device, const std::shared_ptr<Indium::Function>& function, const float* extra, size_t size = count) {
	auto pipeline = device->newComputePipelineState(function);
	auto queue = device->newCommandQueue();
	auto out = device->newBuffer(size * sizeof(float), Indium::ResourceOptions::StorageModeShared);
	std::memset(out->contents(), 0, size * sizeof(float));
	std::shared_ptr<Indium::Buffer> extraBuffer;
	if (extra) {
		extraBuffer = device->newBuffer(extra, count * sizeof(float), Indium::ResourceOptions::StorageModeShared);
	}

	auto commandBuffer = queue->commandBuffer();
	auto encoder = commandBuffer->computeCommandEncoder();
	encoder->setComputePipelineState(pipeline);
	encoder->setBuffer(out, 0, 0);
	if (extraBuffer) {
		encoder->setBuffer(extraBuffer, 0, 1);
	}
	encoder->dispatchThreads(Indium::Size { count, 1, 1 }, Indium::Size { count, 1, 1 });
	encoder->endEncoding();
	commandBuffer->commit();
	commandBuffer->waitUntilCompleted();

	auto data = static_cast<const float*>(out->contents());
	return std::vector<float>(data, data + size);
}

bool all(const std::vector<float>& values, float expected) {
	for (auto value: values) {
		if (value != expected) {
			return false;
		}
	}
	return true;
}

}

int main() {
	Indium::init(nullptr, 0, false);

	{
		auto device = Indium::createSystemDefaultDevice();
		if (!device) {
			std::printf("SKIP no device\n");
			Indium::finit();
			return 0;
		}

		bool keepPollingDevice = true;
		std::thread devicePollingThread([device, &keepPollingDevice]() {
			while (keepPollingDevice) {
				device->pollEvents(UINT64_MAX);
			}
		});

		auto library = device->newLibrary(function_constants_metallib, function_constants_metallib_len);

		{
			auto function = library->newFunction("fc_simple");
			check(function->functionConstants().size() == 2, "fc_simple declares the two constants it uses");
		}

		{
			Indium::FunctionConstantValues values;
			values.setValue(1, Indium::FunctionConstantType::Int, 3);
			values.setValue(2, Indium::FunctionConstantType::Float, bits(2.5f));
			auto function = library->newFunction("fc_simple", values);
			check(function != nullptr && all(run(device, function, nullptr), 7.5f), "mode 3, factor 2.5 gives 7.5");
		}
		{
			Indium::FunctionConstantValues values;
			values.setValue("mode", Indium::FunctionConstantType::Int, static_cast<uint32_t>(-4));
			values.setValue("factor", Indium::FunctionConstantType::Float, bits(0.5f));
			auto function = library->newFunction("fc_simple", values);
			check(function != nullptr && all(run(device, function, nullptr), -2.0f), "the same library, by name: mode -4, factor 0.5 gives -2");
		}

		std::vector<float> extra { 0, 1, 2, 3, 4, 5, 6, 7 };
		{
			Indium::FunctionConstantValues values;
			values.setValue(0, Indium::FunctionConstantType::Bool, 1);
			values.setValue(1, Indium::FunctionConstantType::Int, 2);
			values.setValue(2, Indium::FunctionConstantType::Float, bits(3.0f));
			values.setValue(3, Indium::FunctionConstantType::UInt, 10);
			auto function = library->newFunction("fc_kernel", values);
			auto result = function ? run(device, function, extra.data()) : std::vector<float>();
			bool ok = result.size() == count;
			for (size_t i = 0; ok && i < count; ++i) {
				ok = result[i] == 2 * 3.0f + 10 + extra[i];
			}
			check(ok, "use_scale, opt defined and the extra buffer all take part");
		}
		{
			Indium::FunctionConstantValues values;
			values.setValue(0, Indium::FunctionConstantType::Bool, 0);
			values.setValue(1, Indium::FunctionConstantType::Int, 4);
			values.setValue(2, Indium::FunctionConstantType::Float, bits(100.0f));
			auto function = library->newFunction("fc_kernel", values);
			check(function != nullptr && all(run(device, function, nullptr), 4.0f), "use_scale false ignores factor and the extra buffer, and an undefined opt adds nothing");
		}

		{
			std::string message;
			Indium::FunctionConstantValues wrongType;
			wrongType.setValue(1, Indium::FunctionConstantType::Float, bits(1.0f));
			check(library->newFunction("fc_simple", wrongType, &message) == nullptr && !message.empty(), "a value of another type than the constant is refused");
			// values for constants a function does not declare are ignored: this one is shared
			Indium::FunctionConstantValues shared;
			shared.setValue(1, Indium::FunctionConstantType::Int, 2);
			shared.setValue(2, Indium::FunctionConstantType::Float, bits(4.0f));
			shared.setValue(9, Indium::FunctionConstantType::Int, 1);
			shared.setValue("nope", Indium::FunctionConstantType::Float, 1);
			auto function = library->newFunction("fc_simple", shared, &message);
			check(function != nullptr && all(run(device, function, nullptr), 8.0f), "values for constants the function does not have are ignored");
			check(library->newFunction("no_such_function", Indium::FunctionConstantValues {}) == nullptr, "an unknown function is null");
		}

		{
			// short_constants writes short, ushort and half widened to an int, an int and a float
			auto shortLibrary = device->newLibrary(short_function_constants_metallib, short_function_constants_metallib_len);
			Indium::FunctionConstantValues values;
			values.setValue(0, Indium::FunctionConstantType::Short, static_cast<uint16_t>(-3));
			values.setValue(1, Indium::FunctionConstantType::UShort, 65535);
			values.setValue("half_value", Indium::FunctionConstantType::Half, 0x3e00); // 1.5
			std::string message;
			auto function = shortLibrary ? shortLibrary->newFunction("short_constants", values, &message) : nullptr;
			check(function != nullptr, "a function with 16-bit constants is made");
			if (function) {
				auto out = run(device, function, nullptr);
				int32_t first, second;
				std::memcpy(&first, &out[0], sizeof(first));
				std::memcpy(&second, &out[1], sizeof(second));
				check(first == -3 && second == 65535, "short and ushort constants have their values");
				check(out[2] == 1.5f, "a half constant has its value");
			}
		}

		{
			// vector_constants writes float2, ushort3, uint4, bool2 and half4 constants, a word per component
			auto vectorLibrary = device->newLibrary(vector_function_constants_metallib, vector_function_constants_metallib_len);
			auto words = [](const std::vector<float>& out, size_t first, size_t n) {
				std::vector<uint32_t> result(n);
				std::memcpy(result.data(), out.data() + first, n * sizeof(uint32_t));
				return result;
			};
			std::string message;
			auto declared = vectorLibrary ? vectorLibrary->newFunction("vector_constants") : nullptr;
			bool shapes = declared && declared->functionConstants().size() == 5;
			if (shapes) {
				for (const auto& constant: declared->functionConstants()) {
					size_t want = constant.name == "f2" || constant.name == "b2" ? 2 : constant.name == "u3" ? 3 : 4;
					shapes = shapes && constant.componentCount() == want;
				}
			}
			check(shapes, "vector constants are reflected with their component counts");

			Indium::FunctionConstantValues values;
			values.setVectorValue(0, Indium::FunctionConstantType::Float, { bits(1.5f), bits(-2.0f) });
			values.setVectorValue("u3", Indium::FunctionConstantType::UShort, { 1, 65535, 300 });
			values.setVectorValue(2, Indium::FunctionConstantType::UInt, { 7, 0xffffffff, 0x80000000, 42 });
			values.setVectorValue(3, Indium::FunctionConstantType::Bool, { 0, 1 });
			values.setVectorValue(4, Indium::FunctionConstantType::Half, { 0x3c00, 0xc000, 0x3800, 0x0000 }); // 1, -2, 0.5, 0
			auto function = vectorLibrary ? vectorLibrary->newFunction("vector_constants", values, &message) : nullptr;
			check(function != nullptr, "a function with vector constants is made");
			if (function) {
				auto out = run(device, function, nullptr, 16);
				check(out[0] == 1.5f && out[1] == -2.0f, "a float2 constant has its components");
				check(words(out, 2, 3) == std::vector<uint32_t>({ 1, 65535, 300 }), "a ushort3 constant has its components");
				check(words(out, 5, 4) == std::vector<uint32_t>({ 7, 0xffffffff, 0x80000000, 42 }), "a uint4 constant has its components");
				check(words(out, 9, 2) == std::vector<uint32_t>({ 0, 1 }), "a bool2 constant has its components");
				check(out[11] == 1.0f && out[12] == -2.0f && out[13] == 0.5f && out[14] == 0.0f, "a half4 constant has its components");
			}

			Indium::FunctionConstantValues scalarForVector;
			scalarForVector.setValue(0, Indium::FunctionConstantType::Float, bits(1.0f));
			check(vectorLibrary && vectorLibrary->newFunction("vector_constants", scalarForVector, &message) == nullptr, "a scalar value for a vector constant is refused");
			Indium::FunctionConstantValues wrongCount;
			wrongCount.setVectorValue(2, Indium::FunctionConstantType::UInt, { 1, 2 });
			check(vectorLibrary && vectorLibrary->newFunction("vector_constants", wrongCount, &message) == nullptr, "a vector value with another component count is refused");
		}

		keepPollingDevice = false;
		device->wakeupEventLoop();
		devicePollingThread.join();
	}

	Indium::finit();
	return failures ? 1 : 0;
}
