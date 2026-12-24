// Copyright (C) 2026 Lubos Dolezel
//
// Runs the kernels of visible-functions.metallib (see shadersrc/kernels.ll) with pipelines that link the visible
// functions of the library and of other.metallib, through function tables that the pipelines make, and checks what
// they wrote. Also checks which functions a pipeline gives handles for and which pipelines cannot be made.
// Prints SKIP and exits 0 without a Vulkan device.

#include "visible-functions.h"
#include "other.h"

#include <indium/indium.hpp>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

unsigned failures = 0;

void report(bool ok, const std::string& what) {
	std::printf("%s %s\n", ok ? "PASS" : "FAIL", what.c_str());
	failures += !ok;
}

}

int main() {
	Indium::init(nullptr, 0, false);

	{
		if (Indium::copyAllDevices().empty()) {
			std::printf("SKIP no device\n");
			Indium::finit();
			return 0;
		}

		auto device = Indium::createSystemDefaultDevice();
		std::printf("device: %s\n", device->name().c_str());
		// the bounded wait lets the thread see the flag even if the wakeup comes before it waits
		std::atomic<bool> keepPollingDevice { true };
		std::thread devicePollingThread([&]() {
			while (keepPollingDevice) {
				device->pollEvents(100000000);
			}
		});
		auto queue = device->newCommandQueue();
		auto library = device->newLibrary(visible_functions_metallib, visible_functions_metallib_len);
		auto other = device->newLibrary(other_metallib, other_metallib_len);
		report(library != nullptr, "the library loads");
		report(other != nullptr, "a library of visible functions only loads");

		if (library && other) {
			auto twice = library->newFunction("twice");
			auto negate = library->newFunction("negate");
			auto storeSum = library->newFunction("store_sum");
			auto addTen = other->newFunction("add_ten");
			report(twice && twice->functionType() == Indium::FunctionType::Visible, "a visible function is one");
			report(addTen && addTen->functionType() == Indium::FunctionType::Visible, "the visible function of the other library is one");

			auto linked = [](std::vector<std::shared_ptr<Indium::Function>> functions) {
				auto result = std::make_shared<Indium::LinkedFunctions>();
				result->functions = std::move(functions);
				return result;
			};
			auto pipelineOf = [&](const char* kernel, std::shared_ptr<Indium::LinkedFunctions> functions) {
				Indium::ComputePipelineDescriptor descriptor {};
				descriptor.computeFunction = library->newFunction(kernel);
				descriptor.linkedFunctions = std::move(functions);
				return device->newComputePipelineState(descriptor, Indium::PipelineOption::None, nullptr);
			};

			// runs `pipeline` over `threads` threads with buffer 0 = `table` (or `index`) and buffer `outIndex` = out
			auto run = [&](std::shared_ptr<Indium::ComputePipelineState> pipeline, std::shared_ptr<Indium::Buffer> first, size_t outIndex, size_t threads, std::vector<float> expected, const std::string& what) {
				std::vector<float> out(4, -100.0f);
				auto outBuffer = device->newBuffer(out.data(), out.size() * sizeof(float), Indium::ResourceOptions::StorageModeShared);
				auto commandBuffer = queue->commandBuffer();
				auto encoder = commandBuffer->computeCommandEncoder();
				encoder->setComputePipelineState(pipeline);
				if (first) {
					encoder->setBuffer(first, 0, 0);
				}
				encoder->setBuffer(outBuffer, 0, outIndex);
				encoder->dispatchThreadgroups(Indium::Size { threads, 1, 1 }, Indium::Size { 1, 1, 1 });
				encoder->endEncoding();
				commandBuffer->commit();
				commandBuffer->waitUntilCompleted();
				std::memcpy(out.data(), outBuffer->contents(), out.size() * sizeof(float));
				expected.resize(out.size(), -100.0f);
				bool ok = out == expected;
				for (size_t i = 0; i < out.size() && !ok; ++i) {
					if (out[i] != expected[i]) {
						std::printf("  float %zu is %g, expected %g\n", i, out[i], expected[i]);
						break;
					}
				}
				report(ok, what);
			};

			auto attempt = [&](const std::string& what, auto&& body) {
				try {
					body();
				} catch (const std::exception& e) {
					report(false, what + ": " + e.what());
				}
			};

			attempt("a table of the library's functions", [&]() {
				auto pipeline = pipelineOf("table_call", linked({ twice, negate }));
				auto twiceHandle = pipeline->functionHandle(twice);
				auto negateHandle = pipeline->functionHandle(negate);
				report(twiceHandle && negateHandle, "a pipeline gives handles for its linked functions");
				report(!pipeline->functionHandle(storeSum), "a pipeline gives no handle for a function it does not link");
				auto table = pipeline->newVisibleFunctionTable(Indium::VisibleFunctionTableDescriptor { 3 });
				report(table && table->functionCount() == 3, "a table has the functions it was made for");
				table->setFunctions({ twiceHandle, negateHandle, twiceHandle }, 0);
				run(pipeline, table->buffer(), 1, 3, { 2, -2, 6 }, "each thread calls the function of its table entry");
				table->setFunction(negateHandle, 0);
				run(pipeline, table->buffer(), 1, 1, { -1 }, "a table entry set again calls the new function");
			});

			attempt("a table of functions of two libraries", [&]() {
				auto pipeline = pipelineOf("table_call", linked({ twice, negate, addTen }));
				auto table = pipeline->newVisibleFunctionTable(Indium::VisibleFunctionTableDescriptor { 3 });
				table->setFunctions({ pipeline->functionHandle(addTen), pipeline->functionHandle(twice), pipeline->functionHandle(negate) }, 0);
				run(pipeline, table->buffer(), 1, 3, { 11, 4, -3 }, "a table entry calls a linked function of another library, which calls one of its own library");
			});

			attempt("addresses taken in the kernel", [&]() {
				auto pipeline = pipelineOf("pointer_choice", nullptr);
				for (uint32_t choice: { 0u, 1u }) {
					auto index = device->newBuffer(&choice, sizeof(choice), Indium::ResourceOptions::StorageModeShared);
					run(pipeline, index, 1, 1, { choice ? -3.0f : 6.0f }, "a call through the address of a visible function chosen in the kernel (choice " + std::to_string(choice) + ")");
				}
			});

			attempt("function addresses in a local array", [&]() {
				auto pipeline = pipelineOf("local_table", linked({ twice, negate }));
				auto table = pipeline->newVisibleFunctionTable(Indium::VisibleFunctionTableDescriptor { 1 });
				table->setFunction(pipeline->functionHandle(twice), 0);
				run(pipeline, table->buffer(), 1, 2, { 8, -4 }, "a call through a function address kept in a local array");
			});

			attempt("a direct call and a function that returns nothing", [&]() {
				auto pipeline = pipelineOf("direct_and_void", linked({ storeSum }));
				auto table = pipeline->newVisibleFunctionTable(Indium::VisibleFunctionTableDescriptor { 1 });
				table->setFunction(pipeline->functionHandle(storeSum), 0);
				run(pipeline, table->buffer(), 1, 1, { 10, 5 }, "a direct call of a visible function, and a table entry of a function that returns nothing");
			});

			attempt("a direct call of a function of another library", [&]() {
				bool refused = false;
				try {
					pipelineOf("external_call", nullptr);
				} catch (const std::invalid_argument&) {
					refused = true;
				}
				report(refused, "a pipeline that does not link a function the kernel calls directly is refused");
				run(pipelineOf("external_call", linked({ addTen })), nullptr, 1, 1, { 13 }, "a direct call of a linked function of another library");
			});

			attempt("functions that cannot be linked", [&]() {
				bool refused = false;
				try {
					pipelineOf("table_call", linked({ library->newFunction("pointer_choice") }));
				} catch (const std::invalid_argument&) {
					refused = true;
				}
				report(refused, "a kernel cannot be a linked function");
				refused = false;
				try {
					Indium::ComputePipelineDescriptor descriptor {};
					descriptor.computeFunction = addTen;
					refused = !device->newComputePipelineState(descriptor, Indium::PipelineOption::None, nullptr);
				} catch (const std::exception&) {
					refused = true;
				}
				report(refused, "a visible function cannot be a compute pipeline's function");
			});
		}

		keepPollingDevice = false;
		device->wakeupEventLoop();
		devicePollingThread.join();
	}

	Indium::finit();
	return failures ? 1 : 0;
}
