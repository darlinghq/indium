// Copyright (C) 2026 Lubos Dolezel

#pragma once

#include <indium/device.private.hpp>
#include <indium/library.private.hpp>
#include <iridium/air.hpp>
#include <llvm-c/BitWriter.h>
#include <llvm-c/IRReader.h>

#include <cstdlib>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace AirTest {

// Author an input for Iridium where the supplied metallibs do not contain the needed operands.
inline std::shared_ptr<Indium::Library> authoredLibrary(const std::shared_ptr<Indium::Device>& device,
	const std::string& ir, Iridium::AIR::Function::Type stage, const std::vector<std::string>& names,
	const char* spirvPath = nullptr) {
	std::unique_ptr<LLVMOpaqueContext, decltype(&LLVMContextDispose)> context(LLVMContextCreate(), LLVMContextDispose);
	auto source = LLVMCreateMemoryBufferWithMemoryRangeCopy(ir.data(), ir.size(), "authored AIR");
	LLVMModuleRef parsed = nullptr;
	char* error = nullptr;
	if (LLVMParseIRInContext(context.get(), source, &parsed, &error)) {
		std::string message = error ? error : "LLVM rejected authored AIR";
		LLVMDisposeMessage(error);
		throw std::runtime_error(message);
	}
	std::unique_ptr<LLVMOpaqueModule, decltype(&LLVMDisposeModule)> module(parsed, LLVMDisposeModule);
	std::unique_ptr<LLVMOpaqueMemoryBuffer, decltype(&LLVMDisposeMemoryBuffer)> bitcode(
		LLVMWriteBitcodeToMemoryBuffer(parsed), LLVMDisposeMemoryBuffer);
	using namespace Iridium::SPIRV;
	Builder builder;
	builder.setVersion(1, 5);
	builder.requireCapability(Capability::Shader);
	builder.requireCapability(Capability::PhysicalStorageBufferAddresses);
	builder.setAddressingModel(AddressingModel::PhysicalStorageBuffer64);
	builder.setMemoryModel(MemoryModel::GLSL450);
	Iridium::OutputInfo info;
	std::vector<std::unique_ptr<Iridium::AIR::Function>> entries;
	for (const auto& name: names) {
		// Iridium associates result IDs with LLVM values until the whole module is finalized.
		auto& entry = entries.emplace_back(std::make_unique<Iridium::AIR::Function>(
			stage, name, LLVMGetBufferStart(bitcode.get()), LLVMGetBufferSize(bitcode.get())));
		entry->analyze(builder, info);
	}
	size_t size = 0;
	std::unique_ptr<void, decltype(&std::free)> words(builder.finalize(size), std::free);
	if (spirvPath) {
		std::ofstream output(spirvPath, std::ios::binary);
		output.write(static_cast<const char*>(words.get()), size);
		if (!output) throw std::runtime_error("could not write authored shader for validation");
	}
	return std::make_shared<Indium::PrivateLibrary>(std::dynamic_pointer_cast<Indium::PrivateDevice>(device),
		static_cast<const char*>(words.get()), size, Indium::functionInfosFromTranslation(info));
}

}
