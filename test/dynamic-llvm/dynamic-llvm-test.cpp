#include <iridium/dynamic-llvm.hpp>
#include <cstdio>
#include <iostream>
#include <string>
#include <unistd.h>
#include <vector>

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
	return Iridium::DynamicLLVM::init();
}

static void testCandidateNames() {
	auto deb = Iridium::DynamicLLVM::candidateLibNames("libLLVM-21.so", 21, 1);
	std::vector<std::string> expectDeb = {
		"libLLVM-21.so", "libLLVM-21.so.1", "libLLVM.so.21.1", "libLLVM.so.21",
	};
	check(deb == expectDeb, "Debian host name produces expected deduplicated candidates");

	auto upstream = Iridium::DynamicLLVM::candidateLibNames("libLLVM.so.21.1", 21, 1);
	std::vector<std::string> expectUpstream = {
		"libLLVM.so.21.1", "libLLVM-21.so", "libLLVM-21.so.1", "libLLVM.so.21",
	};
	check(upstream == expectUpstream, "Upstream host name stays first and deduplicates");

	auto empty = Iridium::DynamicLLVM::candidateLibNames("", 21, 1);
	check(empty == expectDeb, "Empty host name falls back to all four standard names");

	auto nullName = Iridium::DynamicLLVM::candidateLibNames(nullptr, 21, 1);
	check(nullName == expectDeb, "Null host name falls back to all four standard names");
}

int main(int argc, char** argv) {
	const std::string mode = (argc > 1) ? argv[1] : "missing";
	testCandidateNames();

	if (mode == "missing") {
		bool ok = true;
		std::string err = captureStderr(callInit, ok);
		check(!ok, "missing mode: init() returns false");
		check(Iridium::DynamicLLVM::loadedVersion() == "unloaded", "missing mode: loadedVersion stays unloaded");
		check(err.find("Iridium: failed to load LLVM 99998") != std::string::npos,
			"missing mode: stderr logs LLVM major failure");
		check(err.find("(tried libLLVM-99998.so, libLLVM-99998.so.1, libLLVM.so.99998.1, libLLVM.so.99998)") != std::string::npos,
			"missing mode: stderr lists all four candidates in order");
	} else if (mode == "fallback-ok") {
		bool ok = false;
		std::string err = captureStderr(callInit, ok);
		check(ok, "fallback-ok mode: init() loads libLLVM.so.99998.1 when libLLVM-99998.so is absent");
		check(Iridium::DynamicLLVM::loadedVersion() == "99998.1.3", "fallback-ok mode: reports loaded version");
		check(err.empty(), "fallback-ok mode: no error logged on success");
		bool ok2 = false;
		std::string err2 = captureStderr(callInit, ok2);
		check(ok2 && err2.empty(), "fallback-ok mode: second init() is idempotent");
		Iridium::DynamicLLVM::finit();
		check(Iridium::DynamicLLVM::loadedVersion() == "unloaded", "fallback-ok mode: finit resets loadedVersion");
	} else if (mode == "fallback-bad") {
		bool ok = true;
		std::string err = captureStderr(callInit, ok);
		check(!ok, "fallback-bad mode: mismatched major returns false");
		check(Iridium::DynamicLLVM::loadedVersion() == "unloaded", "fallback-bad mode: loadedVersion stays unloaded");
		check(err.find("Iridium LLVM version mismatch") != std::string::npos, "fallback-bad mode: logs mismatch");
		check(err.find("from libLLVM.so.99998.1") != std::string::npos,
			"fallback-bad mode: reports the actual fallback library name");
	} else {
		std::cerr << "unknown mode: " << mode << "\n";
		return 2;
	}

	return failures ? 1 : 0;
}
