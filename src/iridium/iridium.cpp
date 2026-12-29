#include <iridium/iridium.hpp>
#include <iridium/translation-budget.hpp>
#include <iridium/air.hpp>
#include <iridium/spirv.hpp>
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

void* Iridium::translate(const void* inputData, size_t inputSize, size_t& outputSize,
	OutputInfo& outputInfo, std::string* errorMessage) {
	return translate(inputData, inputSize, outputSize, outputInfo, errorMessage, nullptr);
}

void* Iridium::translate(const void* inputData, size_t inputSize, size_t& outputSize, OutputInfo& outputInfo,
	std::string* errorMessage, const TranslationLimits* requestedLimits) {
	// translate() is documented to return nullptr on failure. AIR analysis
	// signals unsupported input by throwing, which would otherwise abort the
	// caller (and, inside a Metal app, take down the whole process).
	try {
		const TranslationLimits defaults;
		TranslationBudget budget(requestedLimits ? *requestedLimits : defaults);
		TranslationBudget::Current current(budget);
		budget.count(inputSize, "Metal library input");
		AIR::Library lib(inputData, inputSize);
		SPIRV::Builder builder;

		lib.buildModule(builder, outputInfo);

		budget.beginFunction(); // what the module as a whole declares
		return builder.finalize(outputSize);
	} catch (const std::exception& e) {
		fprintf(stderr, "Iridium: translation failed: %s\n", e.what());
		if (errorMessage) {
			*errorMessage = e.what();
		}
		outputSize = 0;
		return nullptr;
	}
};

void* Iridium::translateLinked(const void* inputData, size_t inputSize, const std::string& entry,
	const std::vector<LinkedFunction>& linked, size_t& outputSize, OutputInfo& outputInfo,
	std::string* errorMessage) {
	return translateLinked(inputData, inputSize, entry, linked, outputSize, outputInfo, errorMessage, nullptr);
}

void* Iridium::translateLinked(const void* inputData, size_t inputSize, const std::string& entry,
	const std::vector<LinkedFunction>& linked, size_t& outputSize, OutputInfo& outputInfo,
	std::string* errorMessage, const TranslationLimits* requestedLimits) {
	try {
		const TranslationLimits defaults;
		TranslationBudget budget(requestedLimits ? *requestedLimits : defaults);
		TranslationBudget::Current current(budget);
		budget.count(inputSize, "Metal library input");
		AIR::Library lib(inputData, inputSize, entry, linked);
		SPIRV::Builder builder;

		lib.buildModule(builder, outputInfo);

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

std::string Iridium::translatorId() {
	return std::string(INDIUM_TRANSLATOR_ID) + "-llvm" + DynamicLLVM::loadedVersion();
};
