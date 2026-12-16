#include <indium/dynamic-vk.hpp>
#include <cstdio>
#include <iostream>
#include <string>
#include <unistd.h>

VkInstance Indium::globalInstance = VK_NULL_HANDLE;

static int failures = 0;

static void check(bool cond, const char* msg) {
	if (!cond) {
		std::cerr << "FAIL: " << msg << "\n";
		++failures;
	}
}

static std::string captureStderr(bool (*fn)(), bool& outResult) {
	int pipefd[2];
	if (pipe(pipefd) != 0) {
		outResult = fn();
		return {};
	}
	fflush(stderr);
	int saved = dup(STDERR_FILENO);
	dup2(pipefd[1], STDERR_FILENO);
	close(pipefd[1]);

	outResult = fn();
	fflush(stderr);

	dup2(saved, STDERR_FILENO);
	close(saved);

	std::string out;
	char buf[256];
	ssize_t n;
	while ((n = read(pipefd[0], buf, sizeof(buf))) > 0) {
		out.append(buf, static_cast<size_t>(n));
	}
	close(pipefd[0]);
	return out;
}

static bool callInit() {
	return Indium::DynamicVK::init();
}

static bool allBootstrapNull() {
	return Indium::DynamicVK::vkGetInstanceProcAddr == nullptr &&
		Indium::DynamicVK::vkCreateInstance == nullptr &&
		Indium::DynamicVK::vkEnumerateInstanceLayerProperties == nullptr &&
		Indium::DynamicVK::vkEnumerateInstanceExtensionProperties == nullptr;
}

int main(int argc, char** argv) {
	const std::string mode = (argc > 1) ? argv[1] : "";

	if (mode == "bad-elf") {
		bool ok = true;
		std::string err = captureStderr(callInit, ok);
		check(!ok, "bad-elf: init() returns false");
		check(allBootstrapNull(), "bad-elf: bootstrap pointers stay null");
		check(err.find("Indium: failed to load libvulkan.so.1:") != std::string::npos,
			"bad-elf: stderr includes dlerror detail");
	} else if (mode == "no-gipa") {
		bool ok = true;
		std::string err = captureStderr(callInit, ok);
		check(!ok, "no-gipa: init() returns false");
		check(allBootstrapNull(), "no-gipa: finit clears bootstrap pointers");
		check(err.find("Indium: libvulkan.so.1 is missing vkGetInstanceProcAddr") != std::string::npos,
			"no-gipa: stderr names missing vkGetInstanceProcAddr");
	} else if (mode == "no-create") {
		bool ok = true;
		std::string err = captureStderr(callInit, ok);
		check(!ok, "no-create: init() returns false");
		check(allBootstrapNull(), "no-create: finit clears vkGetInstanceProcAddr on later failure");
		check(err.find("Indium: libvulkan.so.1 is missing vkCreateInstance") != std::string::npos,
			"no-create: stderr names missing vkCreateInstance");
	} else if (mode == "ok") {
		bool ok = false;
		std::string err = captureStderr(callInit, ok);
		check(ok && err.empty(), "ok: init() succeeds cleanly");
		check(Indium::DynamicVK::vkGetInstanceProcAddr != nullptr &&
			Indium::DynamicVK::vkCreateInstance != nullptr &&
			Indium::DynamicVK::vkEnumerateInstanceLayerProperties != nullptr &&
			Indium::DynamicVK::vkEnumerateInstanceExtensionProperties != nullptr,
			"ok: all four bootstrap pointers resolved");
		bool ok2 = false;
		std::string err2 = captureStderr(callInit, ok2);
		check(ok2 && err2.empty(), "ok: second init() is idempotent");
		Indium::DynamicVK::finit();
		check(allBootstrapNull(), "ok: finit() resets all four bootstrap pointers");
	} else {
		std::cerr << "unknown mode: " << mode << "\n";
		return 2;
	}

	return failures ? 1 : 0;
}
