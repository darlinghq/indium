#include <iridium/dynamic-llvm.hpp>
#include <llvm/Config/llvm-config.h>
#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#ifdef DARLING
	#include <elfcalls.h>
	extern "C" struct elf_calls* _elfcalls;

	#ifdef HOST_LLVM_SONAME
		// Darling's package tooling (elfdep) reads this section to list the library in the package's dependencies.
		__attribute__((used, section("__TEXT,__elfoptional"))) static const char hostLibrarySoname[] = HOST_LLVM_SONAME;
	#endif
#endif

static void* libraryHandle = NULL;
static std::string loadedLLVMVersion = "unloaded";

#define DYNAMICLLVM_FUNCTION_DEF(_name) \
	Iridium::DynamicLLVM::DynamicFunction<decltype(_name)> Iridium::DynamicLLVM::_name(#_name);

IRIDIUM_DYNAMICLLVM_FUNCTION_FOREACH(DYNAMICLLVM_FUNCTION_DEF)

std::vector<std::string> Iridium::DynamicLLVM::candidateLibNames(const char* hostLibName, unsigned major, unsigned minor) {
	std::vector<std::string> names;
	auto addUnique = [&](std::string name) {
		if (!name.empty() && std::find(names.begin(), names.end(), name) == names.end()) {
			names.push_back(std::move(name));
		}
	};
	if (hostLibName) {
		addUnique(hostLibName);
	}
	std::string maj = std::to_string(major);
	addUnique("libLLVM-" + maj + ".so");
	addUnique("libLLVM-" + maj + ".so.1");
	addUnique("libLLVM.so." + maj + "." + std::to_string(minor));
	addUnique("libLLVM.so." + maj);
	return names;
};

bool Iridium::DynamicLLVM::init() {
	if (libraryHandle) {
		return true;
	}
	auto candidates = candidateLibNames(HOST_LLVM_LIBNAME, LLVM_VERSION_MAJOR, LLVM_VERSION_MINOR);
	std::string loadedName;
	for (const auto& name: candidates) {
#ifdef DARLING
		libraryHandle = _elfcalls->dlopen(name.c_str());
#else
		libraryHandle = dlopen(name.c_str(), RTLD_LAZY);
#endif
		if (libraryHandle) {
			loadedName = name;
			break;
		}
	}

	if (!libraryHandle) {
		std::string tried;
		for (size_t i = 0; i < candidates.size(); ++i) {
			if (i > 0) tried += ", ";
			tried += candidates[i];
		}
		fprintf(stderr, "Iridium: failed to load LLVM %d shared library (tried %s); Metal devices will be unavailable\n",
			LLVM_VERSION_MAJOR, tried.c_str());
		return false;
	}
	// LLVM's C API enum values changed in LLVM 23. A different runtime major
	// misclassifies constants and branch instructions even when symbols resolve.
	using GetVersion = void (*)(unsigned*, unsigned*, unsigned*);
	auto getVersion = reinterpret_cast<GetVersion>(resolveSymbol("LLVMGetVersion"));
	unsigned major = 0, minor = 0, patch = 0;
	if (getVersion) getVersion(&major, &minor, &patch);
	if (major != LLVM_VERSION_MAJOR) {
		finit();
		// init() runs from Metal's library constructor, where an escaping exception would terminate every
		// process that loads Metal, so report the mismatch and fail like any other load failure.
		char loaded[64];
		if (getVersion) snprintf(loaded, sizeof loaded, "LLVM %u", major);
		else snprintf(loaded, sizeof loaded, "an LLVM without LLVMGetVersion (older than 16)");
		fprintf(stderr, "Iridium LLVM version mismatch: built with LLVM %d, loaded %s from %s"
			"; rebuild and reinstall the runtime with matching LLVM headers and library\n",
			LLVM_VERSION_MAJOR, loaded, loadedName.c_str());
		return false;
	}
	loadedLLVMVersion = std::to_string(major) + "." + std::to_string(minor) + "." + std::to_string(patch);
	return true;
};

std::string Iridium::DynamicLLVM::loadedVersion() {
	return loadedLLVMVersion;
};

void Iridium::DynamicLLVM::finit() {
	loadedLLVMVersion = "unloaded";
	if (libraryHandle) {
#ifdef DARLING
		_elfcalls->dlclose(libraryHandle);
#else
		dlclose(libraryHandle);
#endif
		libraryHandle = NULL;
	}
};

void* Iridium::DynamicLLVM::resolveSymbol(const char* name) {
#ifdef DARLING
	return _elfcalls->dlsym(libraryHandle, name);
#else
	return dlsym(libraryHandle, name);
#endif
};
