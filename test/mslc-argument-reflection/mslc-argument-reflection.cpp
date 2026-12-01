// A library made from an mslc module and a LibraryReflection reports the arguments the reflection lists, and
// refuses arguments that cannot belong to the function.

#include "shaders-spv.h"

#include <indium/indium.hpp>

#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <thread>
#include <vector>

namespace {

unsigned failures = 0;

void report(bool ok, const char* what) {
	std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
	std::fflush(stdout);
	failures += !ok;
}

const Indium::ArgumentInfo* findArgument(const std::vector<Indium::ArgumentInfo>& args, Indium::ArgumentKind kind, size_t index) {
	for (const auto& arg: args) {
		if (arg.kind == kind && arg.index == index) {
			return &arg;
		}
	}
	return nullptr;
}

// the reflection of shaders.metal: vertexMain has two vertex inputs and a buffer, fragmentMain a buffer, two
// textures and a sampler
Indium::LibraryReflection validReflection() {
	constexpr size_t noIndex = std::numeric_limits<size_t>::max();
	Indium::LibraryReflection reflection;

	auto& vert = reflection.functions["vertexMain"];
	vert.functionType = Indium::FunctionType::Vertex;
	vert.bindings.push_back(Indium::BindingDescriptor { 0, 0, noIndex, Indium::BindingType::VertexInput, Indium::TextureAccessType::Sample });
	vert.bindings.push_back(Indium::BindingDescriptor { 2, 0, noIndex, Indium::BindingType::VertexInput, Indium::TextureAccessType::Sample });
	vert.bindings.push_back(Indium::BindingDescriptor { 0, 0, noIndex, Indium::BindingType::Buffer, Indium::TextureAccessType::Sample });
	vert.arguments.push_back(Indium::ArgumentInfo { Indium::ArgumentKind::VertexInput, 0, "pos", "float4" });
	vert.arguments.push_back(Indium::ArgumentInfo { Indium::ArgumentKind::VertexInput, 2, "uv", "uint2" });
	vert.arguments.push_back(Indium::ArgumentInfo { Indium::ArgumentKind::Buffer, 0, "params", "VertexParams" });

	auto& frag = reflection.functions["fragmentMain"];
	frag.functionType = Indium::FunctionType::Fragment;
	frag.bindings.push_back(Indium::BindingDescriptor { 0, 0, noIndex, Indium::BindingType::Buffer, Indium::TextureAccessType::Sample });
	frag.bindings.push_back(Indium::BindingDescriptor { 0, 1, noIndex, Indium::BindingType::Texture, Indium::TextureAccessType::Sample });
	frag.bindings.push_back(Indium::BindingDescriptor { 1, 2, noIndex, Indium::BindingType::Texture, Indium::TextureAccessType::Sample });
	frag.bindings.push_back(Indium::BindingDescriptor { 0, 3, noIndex, Indium::BindingType::Sampler, Indium::TextureAccessType::Sample });
	frag.arguments.push_back(Indium::ArgumentInfo { Indium::ArgumentKind::Buffer, 0, "params", "FragParams" });
	frag.arguments.push_back(Indium::ArgumentInfo { Indium::ArgumentKind::Texture, 0, "colorTex", "texture2d<float, sample>" });
	frag.arguments.push_back(Indium::ArgumentInfo { Indium::ArgumentKind::Texture, 1, "depthTex", "depth2d<float, sample>" });
	frag.arguments.push_back(Indium::ArgumentInfo { Indium::ArgumentKind::Sampler, 0, "samp", "" });

	return reflection;
}

} // namespace

int main() {
	Indium::init(nullptr, 0, false);

	{
		if (Indium::copyAllDevices().empty()) {
			std::printf("SKIP no device\n");
			Indium::finit();
			return 0;
		}

		auto device = Indium::createSystemDefaultDevice();
		bool keepPolling = true;
		std::thread pollingThread([&]() {
			while (keepPolling) {
				device->pollEvents(UINT64_MAX);
			}
		});

		std::string error;
		auto library = device->newLibrary(shaders_spv, shaders_spv_len, validReflection(), &error);
		report(library != nullptr, "multi-entry-point mslc module loads");
		if (!library) {
			std::printf("newLibrary failed: %s\n", error.c_str());
		}

		if (library) {
			auto vertexFn = library->newFunction("vertexMain");
			auto fragFn = library->newFunction("fragmentMain");
			report(vertexFn != nullptr && fragFn != nullptr, "vertexMain and fragmentMain functions resolve");

			if (vertexFn && fragFn) {
				const auto& vArgs = vertexFn->argumentInfo();
				const auto* posArg = findArgument(vArgs, Indium::ArgumentKind::VertexInput, 0);
				const auto* uvArg = findArgument(vArgs, Indium::ArgumentKind::VertexInput, 2);
				const auto* vBufArg = findArgument(vArgs, Indium::ArgumentKind::Buffer, 0);
				report(vArgs.size() == 3
					&& posArg && posArg->name == "pos" && posArg->typeName == "float4"
					&& uvArg && uvArg->name == "uv" && uvArg->typeName == "uint2"
					&& vBufArg && vBufArg->name == "params" && vBufArg->typeName == "VertexParams",
					"vertexMain reports the vertex inputs and the buffer the reflection lists");

				const auto& fArgs = fragFn->argumentInfo();
				const auto* colorArg = findArgument(fArgs, Indium::ArgumentKind::Texture, 0);
				const auto* depthArg = findArgument(fArgs, Indium::ArgumentKind::Texture, 1);
				const auto* fBufArg = findArgument(fArgs, Indium::ArgumentKind::Buffer, 0);
				const auto* sampArg = findArgument(fArgs, Indium::ArgumentKind::Sampler, 0);
				report(fArgs.size() == 4
					&& colorArg && colorArg->name == "colorTex" && colorArg->typeName == "texture2d<float, sample>"
					&& depthArg && depthArg->name == "depthTex" && depthArg->typeName == "depth2d<float, sample>"
					&& fBufArg && fBufArg->name == "params" && fBufArg->typeName == "FragParams"
					&& sampArg && sampArg->name == "samp",
					"fragmentMain reports the textures, buffer and sampler the reflection lists");
			}
		}

		auto expectRejected = [&](const char* what, const Indium::LibraryReflection& bad) {
			std::string msg;
			auto rejected = device->newLibrary(shaders_spv, shaders_spv_len, bad, &msg);
			report(!rejected && !msg.empty(), what);
		};

		{
			auto bad = validReflection();
			bad.functions["fragmentMain"].arguments.push_back(Indium::ArgumentInfo { Indium::ArgumentKind::VertexInput, 0, "bad", "" });
			expectRejected("rejects a vertex input of a fragment function", bad);
		}

		{
			auto bad = validReflection();
			bad.functions["vertexMain"].arguments.push_back(Indium::ArgumentInfo { Indium::ArgumentKind::VertexInput, 0, "dup", "" });
			expectRejected("rejects two arguments of one function with the same kind and index", bad);
		}

		{
			auto bad = validReflection();
			bad.functions["vertexMain"].arguments.push_back(Indium::ArgumentInfo { static_cast<Indium::ArgumentKind>(99), 0, "bad", "" });
			expectRejected("rejects an argument of an unknown kind", bad);
		}

		keepPolling = false;
		device->wakeupEventLoop();
		pollingThread.join();
	}

	Indium::finit();
	return failures ? 1 : 0;
}
