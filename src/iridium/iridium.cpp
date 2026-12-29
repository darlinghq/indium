#include <iridium/iridium.hpp>
#include <iridium/translation-budget.hpp>
#include <iridium/air.hpp>
#include <iridium/spirv.hpp>
#include <iridium/stage-in-region.private.hpp>
#include <iridium/dynamic-llvm.hpp>

#include <llvm-c/Core.h>
#include <iridium-id.hpp>

#include <cstdio>
#include <cstdlib>
#include <stdexcept>

bool Iridium::init() {
	return Iridium::DynamicLLVM::init();
};

void Iridium::finit() {
	Iridium::DynamicLLVM::finit();
};

static void* translateLibrary(const void* inputData, size_t inputSize, const std::string* entry,
	size_t& outputSize, Iridium::OutputInfo& outputInfo, std::string* errorMessage,
	const Iridium::TranslationLimits* requestedLimits,
	Iridium::AIR::StageInRegionBinding regionBinding = Iridium::AIR::StageInRegionBinding::SpecializationConstants) {
	// translate() is documented to return nullptr on failure. AIR analysis
	// signals unsupported input by throwing, which would otherwise abort the
	// caller (and, inside a Metal app, take down the whole process).
	try {
		const Iridium::TranslationLimits defaults;
		Iridium::TranslationBudget budget(requestedLimits ? *requestedLimits : defaults);
		Iridium::TranslationBudget::Current current(budget);
		budget.count(inputSize, "Metal library input");
		Iridium::AIR::Library lib(inputData, inputSize, entry);
		Iridium::SPIRV::Builder builder;

		lib.buildModule(builder, outputInfo, regionBinding);

		budget.beginFunction(); // what the module as a whole declares
		return builder.finalize(outputSize);
	} catch (const std::exception& e) {
		if (!entry) fprintf(stderr, "Iridium: translation failed: %s\n", e.what());
		if (errorMessage) {
			*errorMessage = e.what();
		}
		outputSize = 0;
		return nullptr;
	}
};

void* Iridium::translate(const void* inputData, size_t inputSize, size_t& outputSize, OutputInfo& outputInfo, std::string* errorMessage) {
	return translateLibrary(inputData, inputSize, nullptr, outputSize, outputInfo, errorMessage, nullptr);
};

void* Iridium::translateEntry(const void* inputData, size_t inputSize, const std::string& entry,
	size_t& outputSize, OutputInfo& outputInfo, std::string* errorMessage) {
	return translateLibrary(inputData, inputSize, &entry, outputSize, outputInfo, errorMessage, nullptr);
};

void* Iridium::translate(const void* inputData, size_t inputSize, size_t& outputSize,
	OutputInfo& outputInfo, std::string* errorMessage, const TranslationLimits* limits) {
	return translateLibrary(inputData, inputSize, nullptr, outputSize, outputInfo, errorMessage, limits);
}

static void* translateLinkedLibrary(const void* inputData, size_t inputSize, const std::string& entry,
	const std::vector<Iridium::LinkedFunction>& linked, size_t& outputSize, Iridium::OutputInfo& outputInfo,
	Iridium::AIR::StageInRegionBinding regionBinding, std::string* errorMessage,
	const Iridium::TranslationLimits* requestedLimits = nullptr) {
	using namespace Iridium;
	try {
		const TranslationLimits defaults;
		TranslationBudget budget(requestedLimits ? *requestedLimits : defaults);
		TranslationBudget::Current current(budget);
		budget.count(inputSize, "Metal library input");
		AIR::Library lib(inputData, inputSize, entry, linked);
		SPIRV::Builder builder;

		lib.buildModule(builder, outputInfo, regionBinding);

		budget.beginFunction(); // what the module as a whole declares
		return builder.finalize(outputSize);
	} catch (const std::exception& e) {
		if (errorMessage) {
			*errorMessage = e.what();
		}
		outputSize = 0;
		return nullptr;
	}
};

void* Iridium::translateWithStageInRegionBuffer(const void* data, size_t size, size_t& outputSize,
	OutputInfo& outputInfo, std::string* errorMessage) {
	return translateLibrary(data, size, nullptr, outputSize, outputInfo, errorMessage, nullptr,
		AIR::StageInRegionBinding::BufferAddress);
};

void* Iridium::translateEntryWithStageInRegionBuffer(const void* data, size_t size, const std::string& entry,
	size_t& outputSize, OutputInfo& outputInfo, std::string* errorMessage) {
	return translateLibrary(data, size, &entry, outputSize, outputInfo, errorMessage, nullptr,
		AIR::StageInRegionBinding::BufferAddress);
};

void* Iridium::translateLinked(const void* data, size_t size, const std::string& entry,
	const std::vector<LinkedFunction>& linked, size_t& outputSize, OutputInfo& outputInfo, std::string* errorMessage) {
	return translateLinkedLibrary(data, size, entry, linked, outputSize, outputInfo,
		AIR::StageInRegionBinding::SpecializationConstants, errorMessage);
};

void* Iridium::translateLinked(const void* data, size_t size, const std::string& entry,
	const std::vector<LinkedFunction>& linked, size_t& outputSize, OutputInfo& outputInfo,
	std::string* errorMessage, const TranslationLimits* limits) {
	return translateLinkedLibrary(data, size, entry, linked, outputSize, outputInfo,
		AIR::StageInRegionBinding::SpecializationConstants, errorMessage, limits);
}

void* Iridium::translateLinkedWithStageInRegionBuffer(const void* data, size_t size, const std::string& entry,
	const std::vector<LinkedFunction>& linked, size_t& outputSize, OutputInfo& outputInfo, std::string* errorMessage) {
	return translateLinkedLibrary(data, size, entry, linked, outputSize, outputInfo,
		AIR::StageInRegionBinding::BufferAddress, errorMessage);
};

std::string Iridium::translatorId() {
	return std::string(INDIUM_TRANSLATOR_ID) + "-llvm" + DynamicLLVM::loadedVersion();
};
