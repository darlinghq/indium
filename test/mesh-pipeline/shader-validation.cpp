// Copyright (C) 2026 Lubos Dolezel

#include "shader-validation.hpp"

#include <indium/shader-module-test.private.hpp>

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

extern char** environ;

namespace {

PFN_vkCreateShaderModule createShaderModule;
std::mutex shaderModulesMutex;
std::vector<std::vector<uint8_t>> shaderModules;

VKAPI_ATTR VkResult VKAPI_CALL captureShaderModule(VkDevice device, const VkShaderModuleCreateInfo* info,
	const VkAllocationCallbacks* allocator, VkShaderModule* module) {
	{
		std::lock_guard lock(shaderModulesMutex);
		auto bytes = reinterpret_cast<const uint8_t*>(info->pCode);
		shaderModules.emplace_back(bytes, bytes + info->codeSize);
	}
	return createShaderModule(device, info, allocator, module);
}

bool validateShaderModule(char* validator, const std::vector<uint8_t>& bytes) {
	char path[] = "mesh-pipeline-XXXXXX";
	int fd = mkstemp(path);
	if (fd < 0) return false;
	FILE* file = fdopen(fd, "wb");
	bool valid = file && std::fwrite(bytes.data(), 1, bytes.size(), file) == bytes.size();
	if (file) valid = std::fclose(file) == 0 && valid;
	else close(fd);
	if (valid) {
		char targetOption[] = "--target-env";
		char target[] = "vulkan1.3";
		char* args[] = { validator, targetOption, target, path, nullptr };
		pid_t child;
		valid = posix_spawnp(&child, validator, nullptr, nullptr, args, environ) == 0;
		if (valid) {
			int status = 0;
			pid_t waited;
			do {
				waited = waitpid(child, &status, 0);
			} while (waited < 0 && errno == EINTR);
			valid = waited == child && WIFEXITED(status) && WEXITSTATUS(status) == 0;
		}
	}
	unlink(path);
	return valid;
}

}

void startShaderModuleValidation() {
	createShaderModule = Indium::exchangeShaderModuleForTesting(captureShaderModule);
}

bool finishShaderModuleValidation(char* validator) {
	Indium::exchangeShaderModuleForTesting(createShaderModule);
	size_t invalidModules = 0;
	for (size_t i = 0; i < shaderModules.size(); ++i) {
		if (!validateShaderModule(validator, shaderModules[i])) {
			std::fprintf(stderr, "FAIL Vulkan shader module %zu of %zu\n", i + 1, shaderModules.size());
			++invalidModules;
		}
	}
	std::printf("Validated %zu of %zu Vulkan shader modules\n", shaderModules.size() - invalidModules, shaderModules.size());
	return !shaderModules.empty() && invalidModules == 0;
}
