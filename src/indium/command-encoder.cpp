#include <indium/command-encoder.hpp>
#include <indium/command-encoder.private.hpp>

#include <atomic>

Indium::CommandEncoder::~CommandEncoder() {};

uint64_t Indium::nextFunctionResourcesRevision() {
	static std::atomic<uint64_t> last { 0 };
	return ++last;
};
