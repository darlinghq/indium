// Copyright (C) 2026 Lubos Dolezel

#include <indium/function-table.private.hpp>
#include <iridium/stage-in-region.private.hpp>
#include <indium/buffer.hpp>
#include <indium/device.private.hpp>
#include <indium/library.private.hpp>

#include <iridium/iridium.hpp>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <stdexcept>

Indium::FunctionHandle::~FunctionHandle() {};
Indium::VisibleFunctionTable::~VisibleFunctionTable() {};

Indium::PrivateFunctionHandle::PrivateFunctionHandle(std::shared_ptr<PrivateDevice> device, const std::string& name):
	_device(device),
	_name(name),
	_tableValue(Iridium::visibleFunctionAddress(name))
{};

std::shared_ptr<Indium::Device> Indium::PrivateFunctionHandle::device() {
	return _device;
};

Indium::FunctionType Indium::PrivateFunctionHandle::functionType() const {
	return FunctionType::Visible;
};

const std::string& Indium::PrivateFunctionHandle::name() const {
	return _name;
};

uint64_t Indium::PrivateFunctionHandle::tableValue() const {
	return _tableValue;
};

Indium::PrivateVisibleFunctionTable::PrivateVisibleFunctionTable(std::shared_ptr<PrivateDevice> device, const VisibleFunctionTableDescriptor& descriptor):
	_device(device),
	_functionCount(descriptor.functionCount)
{
	// a table of no functions still gets a buffer, so that an encoder has something to bind
	std::vector<uint64_t> entries(std::max<size_t>(_functionCount, 1), 0);
	_buffer = _device->newBuffer(entries.data(), entries.size() * sizeof(uint64_t), ResourceOptions::StorageModeShared);
	if (!_buffer) {
		throw std::runtime_error("The buffer of a function table could not be created");
	}
};

std::shared_ptr<Indium::Device> Indium::PrivateVisibleFunctionTable::device() {
	return _device;
};

size_t Indium::PrivateVisibleFunctionTable::functionCount() const {
	return _functionCount;
};

void Indium::PrivateVisibleFunctionTable::setFunction(std::shared_ptr<FunctionHandle> function, size_t index) {
	if (index >= _functionCount) {
		return;
	}
	uint64_t value = function ? function->tableValue() : 0;
	std::memcpy(static_cast<char*>(_buffer->contents()) + index * sizeof(uint64_t), &value, sizeof(value));
	_buffer->didModifyRange(Range<size_t> { index * sizeof(uint64_t), sizeof(value) });
};

void Indium::PrivateVisibleFunctionTable::setFunctions(const std::vector<std::shared_ptr<FunctionHandle>>& functions, size_t start) {
	for (size_t i = 0; i < functions.size(); ++i) {
		setFunction(functions[i], start + i);
	}
};

std::shared_ptr<Indium::Buffer> Indium::PrivateVisibleFunctionTable::buffer() {
	return _buffer;
};

namespace {
	std::vector<std::shared_ptr<Indium::PrivateFunction>> allLinked(const std::shared_ptr<Indium::LinkedFunctions>& linked) {
		std::vector<std::shared_ptr<Indium::PrivateFunction>> result;
		if (!linked) {
			return result;
		}
		auto add = [&](const std::vector<std::shared_ptr<Indium::Function>>& functions) {
			for (const auto& function: functions) {
				auto privateFunction = std::dynamic_pointer_cast<Indium::PrivateFunction>(function);
				if (!privateFunction || privateFunction->functionType() != Indium::FunctionType::Visible) {
					throw std::invalid_argument("A linked function is not a visible function");
				}
				bool seen = std::any_of(result.begin(), result.end(), [&](const auto& other) {
					return other->library() == privateFunction->library() && other->name() == privateFunction->name();
				});
				if (!seen) {
					result.push_back(privateFunction);
				}
			}
		};
		add(linked->functions);
		add(linked->binaryFunctions);
		add(linked->privateFunctions);
		for (const auto& [name, group]: linked->groups) {
			add(group);
		}
		return result;
	}

	// throws when the function calls a visible function that neither its library nor `linked` has
	void checkExternalFunctions(const Indium::PrivateFunction& function,
		const std::vector<std::shared_ptr<Indium::PrivateFunction>>& linked,
		const std::vector<std::shared_ptr<Indium::Library>>& dynamicLibraries) {
		for (const auto& name: function.functionInfo().externalFunctions) {
			bool found = std::any_of(linked.begin(), linked.end(), [&](const auto& candidate) {
				return candidate->name() == name;
			});
			found = found || std::any_of(dynamicLibraries.begin(), dynamicLibraries.end(), [&](const auto& library) {
				return library && std::find(library->exportedFunctions().begin(), library->exportedFunctions().end(), name) != library->exportedFunctions().end();
			});
			if (!found) {
				throw std::invalid_argument("The function " + function.name() + " calls the missing symbol " + name);
			}
		}
	}
};

std::shared_ptr<Indium::Function> Indium::linkPipelineFunction(const std::shared_ptr<PrivateDevice>& device,
	const std::shared_ptr<Function>& function, const std::shared_ptr<LinkedFunctions>& linked,
	const std::vector<std::shared_ptr<Library>>& dynamicLibraries) {
	auto privateFunction = std::dynamic_pointer_cast<PrivateFunction>(function);
	auto functions = allLinked(linked);
	if (!privateFunction) {
		return function;
	}
	checkExternalFunctions(*privateFunction, functions, dynamicLibraries);
	const auto& info = privateFunction->functionInfo();
	// the library's translation has no direct calls of visible functions of other libraries, and calls every visible
	// function of the library through addresses, which covers a pipeline that links none of other libraries
	bool otherLibraries = std::any_of(functions.begin(), functions.end(), [&](const auto& candidate) {
		return candidate->library() != privateFunction->library();
	});
	if (info.externalFunctions.empty() && (!info.callsThroughAddresses || !otherLibraries)) {
		return function;
	}

	const auto& air = privateFunction->library()->air();
	if (!air) {
		throw std::invalid_argument("The function " + privateFunction->name() + " was not made from a Metal library, so it cannot be linked with visible functions");
	}
	std::vector<Iridium::LinkedFunction> linkedFunctions;
	for (const auto& candidate: functions) {
		const auto& stitched = candidate->library()->stitchedAir();
		auto bitcode = stitched.find(candidate->name());
		if (bitcode != stitched.end()) {
			linkedFunctions.push_back({ bitcode->second.data(), bitcode->second.size(), candidate->name(), false, true });
			continue;
		}
		const auto& candidateAir = candidate->library()->air();
		if (!candidateAir) {
			throw std::invalid_argument("The linked function " + candidate->name() + " was not made from a Metal library");
		}
		linkedFunctions.push_back(Iridium::LinkedFunction { candidateAir->data(), candidateAir->size(), candidate->name() });
	}
	// translateLinked replaces an earlier definition of the same symbol with a later one. Add the
	// libraries backwards so the first library in Metal's lookup order wins.
	for (auto library = dynamicLibraries.rbegin(); library != dynamicLibraries.rend(); ++library) {
		auto privateLibrary = std::dynamic_pointer_cast<PrivateLibrary>(*library);
		if (!privateLibrary || !privateLibrary->isDynamic() || !privateLibrary->air()) {
			throw std::invalid_argument("A preloaded library is not a dynamic Metal library");
		}
		for (const auto& name: privateLibrary->exportedFunctions()) {
			linkedFunctions.push_back(Iridium::LinkedFunction {
				privateLibrary->air()->data(), privateLibrary->air()->size(), name, true
			});
		}
	}

	size_t size = 0;
	Iridium::OutputInfo outputInfo;
	std::string error;
	std::unique_ptr<void, decltype(&std::free)> spirv(
		Iridium::translateLinkedWithStageInRegionBuffer(air->data(), air->size(), privateFunction->name(),
			linkedFunctions, size, outputInfo, &error), std::free);
	if (!spirv) {
		throw std::runtime_error("The function " + privateFunction->name() + " could not be translated with its linked functions: " + error);
	}
	auto library = std::make_shared<PrivateLibrary>(device, static_cast<const char*>(spirv.get()), size,
		functionInfosFromTranslation(outputInfo), std::unordered_map<std::string, std::vector<uint32_t>> {}, true);
	auto result = std::dynamic_pointer_cast<PrivateFunction>(library->newFunction(privateFunction->name()));
	if (!result) {
		throw std::runtime_error("The translation of " + privateFunction->name() + " with its linked functions has no such function");
	}
	result->copySpecialization(*privateFunction);
	return result;
};

void Indium::checkRenderLinkedFunctions(const std::shared_ptr<Function>& function, const std::shared_ptr<LinkedFunctions>& linked) {
	auto privateFunction = std::dynamic_pointer_cast<PrivateFunction>(function);
	if (!privateFunction) {
		return;
	}
	auto functions = allLinked(linked);
	for (const auto& candidate: functions) {
		if (candidate->library() != privateFunction->library()
			&& !candidate->library()->stitchedAir().count(candidate->name())) {
			throw std::invalid_argument("The linked function " + candidate->name() + " is not in the library of the stage's function; a render pipeline links visible functions of that library only");
		}
	}
};

std::shared_ptr<Indium::FunctionHandle> Indium::linkedFunctionHandle(const std::shared_ptr<PrivateDevice>& device, const std::shared_ptr<LinkedFunctions>& linked, const std::shared_ptr<Function>& function) {
	if (!linked || !function) {
		return nullptr;
	}
	auto matches = [&](const std::vector<std::shared_ptr<Function>>& functions) {
		return std::any_of(functions.begin(), functions.end(), [&](const std::shared_ptr<Function>& candidate) {
			if (candidate == function) {
				return true;
			}
			// another Function object of the same function of the same library
			auto a = std::dynamic_pointer_cast<PrivateFunction>(candidate);
			auto b = std::dynamic_pointer_cast<PrivateFunction>(function);
			return a && b && a->library() == b->library() && a->name() == b->name();
		});
	};
	if (!matches(linked->functions) && !matches(linked->binaryFunctions)) {
		return nullptr;
	}
	return std::make_shared<PrivateFunctionHandle>(device, function->name());
};
