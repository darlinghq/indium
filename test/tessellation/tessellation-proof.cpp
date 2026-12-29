// Copyright (C) 2026 Lubos Dolezel

#include "tess-more.h"

#include <set>
#include <indium/indium.hpp>
#include <indium/device.private.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace {
	unsigned failures = 0;

	void report(bool success, const std::string& message) {
		std::printf("%s %s\n", success ? "PASS" : "FAIL", message.c_str());
		failures += !success;
	}

	Indium::BindingDescriptor bufferBinding(size_t index, size_t member) {
		Indium::BindingDescriptor result;
		result.index = index;
		result.type = Indium::BindingType::Buffer;
		result.addressBlockMember = member;
		return result;
	}

	Indium::BindingDescriptor vertexInputBinding(size_t index) {
		Indium::BindingDescriptor result;
		result.index = index;
		result.type = Indium::BindingType::VertexInput;
		return result;
	}

	Indium::LibraryReflection reflection() {
		Indium::LibraryReflection result;
		for (const auto& entry: { std::pair { "countTriangle", Indium::PatchType::Triangle },
			std::pair { "countQuad", Indium::PatchType::Quad } }) {
			auto& function = result.functions[entry.first];
			function.functionType = Indium::FunctionType::PostTessellationVertex;
			function.patchType = entry.second;
			function.patchControlPointCount = entry.second == Indium::PatchType::Triangle ? 3 : 4;
			function.bindings = { bufferBinding(0, 0), bufferBinding(1, 1) };
			function.stageInterface.push_back({ "color", "float4", 0 });
		}
		auto& shade = result.functions["countShade"];
		shade.functionType = Indium::FunctionType::Fragment;
		shade.stageInterface.push_back({ "color", "float4", 0 });
		auto addRasterOutput = [&](Indium::FunctionReflection& function) {
			function.stageInterface.push_back({ "color", "float4", 0 });
		};
		auto& inspect = result.functions["inspectPatch"];
		inspect.functionType = Indium::FunctionType::PostTessellationVertex;
		inspect.patchType = Indium::PatchType::Triangle;
		inspect.patchControlPointCount = 3;
		inspect.patchIDPatchLocation = 2;
		inspect.bindings = { bufferBinding(10, 0) };
		addRasterOutput(inspect);
		for (const char* family: { "Float", "UInt", "Int" }) {
			auto& ordinary = result.functions[std::string("ordinary") + family];
			ordinary.functionType = Indium::FunctionType::Vertex;
			ordinary.bindings = { vertexInputBinding(0), vertexInputBinding(1), bufferBinding(10, 0) };
			addRasterOutput(ordinary);
			auto& patch = result.functions[std::string("patch") + family];
			patch.functionType = Indium::FunctionType::PostTessellationVertex;
			patch.patchType = Indium::PatchType::Triangle;
			patch.patchControlPointCount = 3;
			patch.bindings = { bufferBinding(10, 0) };
			addRasterOutput(patch);
		}
		auto& prepare = result.functions["preparePatchInputs"];
		prepare.functionType = Indium::FunctionType::Kernel;
		prepare.bindings = { bufferBinding(0, 0), bufferBinding(1, 1), bufferBinding(2, 2) };
		return result;
	}

	uint16_t half(unsigned value) {
		static constexpr uint16_t values[] { 0, 0x3c00, 0x4000, 0x4200, 0x4400, 0x4500, 0x4600 };
		return value < std::size(values) ? values[value] : 0;
	}

	struct Rig {
		std::shared_ptr<Indium::Device> device;
		std::shared_ptr<Indium::CommandQueue> queue;
		std::shared_ptr<Indium::Library> library;
		std::shared_ptr<Indium::Texture> target;
	};

	std::shared_ptr<Indium::RenderPipelineState> pipeline(Rig& rig, const char* function,
		Indium::TessellationPartitionMode partition,
		Indium::TessellationFactorStepFunction step = Indium::TessellationFactorStepFunction::Constant,
		std::optional<Indium::VertexDescriptor> vertex = std::nullopt,
		Indium::TessellationControlPointIndexType indexType = Indium::TessellationControlPointIndexType::None) {
		Indium::RenderPipelineDescriptor descriptor {};
		descriptor.vertexFunction = rig.library->newFunction(function);
		descriptor.fragmentFunction = rig.library->newFunction("countShade");
		descriptor.colorAttachments.emplace_back();
		descriptor.colorAttachments[0].pixelFormat = Indium::PixelFormat::RGBA8Unorm;
		descriptor.tessellationPartitionMode = partition;
		descriptor.tessellationFactorStepFunction = step;
		descriptor.vertexDescriptor = std::move(vertex);
		descriptor.tessellationControlPointIndexType = indexType;
		return rig.device->newRenderPipelineState(descriptor);
	}

	Indium::RenderPassDescriptor renderPass(Rig& rig) {
		Indium::RenderPassDescriptor pass {};
		pass.colorAttachments.emplace_back();
		pass.colorAttachments[0].texture = rig.target;
		pass.colorAttachments[0].loadAction = Indium::LoadAction::Clear;
		pass.colorAttachments[0].storeAction = Indium::StoreAction::Store;
		return pass;
	}

	struct DomainResult {
		uint32_t count = 0;
		std::vector<std::array<float, 4>> coordinates;
	};

	DomainResult drawDomain(Rig& rig, const std::shared_ptr<Indium::RenderPipelineState>& state,
		const void* factors, size_t factorSize, size_t controlPoints) {
		auto factorBuffer = rig.device->newBuffer(factors, factorSize, Indium::ResourceOptions::StorageModeShared);
		auto countBuffer = rig.device->newBuffer(sizeof(uint32_t), Indium::ResourceOptions::StorageModeShared);
		auto coordinateBuffer = rig.device->newBuffer(4096 * sizeof(std::array<float, 4>),
			Indium::ResourceOptions::StorageModeShared);
		std::memset(countBuffer->contents(), 0, countBuffer->length());
		std::memset(coordinateBuffer->contents(), 0, coordinateBuffer->length());
		auto commands = rig.queue->commandBuffer();
		auto encoder = commands->renderCommandEncoder(renderPass(rig));
		encoder->setRenderPipelineState(state);
		encoder->setVertexBuffer(countBuffer, 0, 0);
		encoder->setVertexBuffer(coordinateBuffer, 0, 1);
		encoder->setTessellationFactorBuffer(factorBuffer, 0, 0);
		encoder->drawPatches(controlPoints, 0, 1, nullptr, 0, 1, 0);
		encoder->endEncoding();
		commands->commit();
		commands->waitUntilCompleted();
		DomainResult result;
		result.count = *static_cast<const uint32_t*>(countBuffer->contents());
		auto values = static_cast<const std::array<float, 4>*>(coordinateBuffer->contents());
		result.coordinates.assign(values, values + std::min<size_t>(result.count, 4096));
		return result;
	}

	// The vertex function runs at least once for each domain point and may run more often for one (NVIDIA does for
	// points that patches' triangles share), so the points are counted by their coordinates.
	unsigned distinctPoints(const DomainResult& result) {
		std::set<std::array<long, 4>> points;
		for (const auto& value: result.coordinates) {
			std::array<long, 4> key;
			for (size_t i = 0; i < 4; ++i) key[i] = std::lround(value[i] * 65536);
			points.insert(key);
		}
		return points.size();
	}

	unsigned roundedSegments(Indium::TessellationPartitionMode mode, unsigned factor) {
		switch (mode) {
			case Indium::TessellationPartitionMode::Integer: return factor;
			case Indium::TessellationPartitionMode::Pow2: {
				unsigned result = 1;
				while (result < factor) result *= 2;
				return result;
			}
			case Indium::TessellationPartitionMode::FractionalOdd: return factor % 2 ? factor : factor + 1;
			case Indium::TessellationPartitionMode::FractionalEven: return factor <= 2 ? 2 : factor % 2 ? factor + 1 : factor;
		}
		return 0;
	}

	const char* modeName(Indium::TessellationPartitionMode mode) {
		switch (mode) {
			case Indium::TessellationPartitionMode::Pow2: return "pow2";
			case Indium::TessellationPartitionMode::Integer: return "integer";
			case Indium::TessellationPartitionMode::FractionalOdd: return "fractional odd";
			case Indium::TessellationPartitionMode::FractionalEven: return "fractional even";
		}
		return "unknown";
	}

	unsigned triangleDomainPoints(unsigned segments) {
		if (segments % 2) {
			const unsigned rings = (segments + 1) / 2;
			return 3 * rings * rings;
		}
		const unsigned rings = segments / 2;
		return 3 * rings * (rings + 1) + 1;
	}

	void domainCounts(Rig& rig) {
		for (auto mode: { Indium::TessellationPartitionMode::Pow2, Indium::TessellationPartitionMode::Integer,
			Indium::TessellationPartitionMode::FractionalOdd, Indium::TessellationPartitionMode::FractionalEven }) {
			auto triangle = pipeline(rig, "countTriangle", mode);
			auto quad = pipeline(rig, "countQuad", mode);
			for (unsigned factor = 1; factor <= 5; ++factor) {
				const unsigned segments = roundedSegments(mode, factor);
				std::array<uint16_t, 4> triangleFactors { half(factor), half(factor), half(factor), half(factor) };
				std::array<uint16_t, 6> quadFactors { half(factor), half(factor), half(factor), half(factor), half(factor), half(factor) };
				auto triangleResult = drawDomain(rig, triangle, triangleFactors.data(), sizeof(triangleFactors), 3);
				auto quadResult = drawDomain(rig, quad, quadFactors.data(), sizeof(quadFactors), 4);
				const unsigned triangleExpected = triangleDomainPoints(segments);
				const unsigned quadExpected = (segments + 1) * (segments + 1);
				report(distinctPoints(triangleResult) == triangleExpected, std::string("triangle distinct domain points, ")
					+ modeName(mode) + " factor " + std::to_string(factor) + ": "
					+ std::to_string(distinctPoints(triangleResult)) + " == " + std::to_string(triangleExpected));
				report(distinctPoints(quadResult) == quadExpected, std::string("quad distinct domain points, ")
					+ modeName(mode) + " factor " + std::to_string(factor) + ": "
					+ std::to_string(distinctPoints(quadResult)) + " == " + std::to_string(quadExpected));
			}
		}
	}

	void unavailableFeature(Rig& rig) {
		auto device = std::dynamic_pointer_cast<Indium::PrivateDevice>(rig.device);
		device->setTessellationShaderDisabledForTest(true);
		const bool querySaysNo = !rig.device->supportsTessellation();
		bool namedError = false;
		try {
			pipeline(rig, "countTriangle", Indium::TessellationPartitionMode::Integer);
		} catch (const std::exception& error) {
			namedError = std::string(error.what()).find("tessellationShader") != std::string::npos;
		}
		device->setTessellationShaderDisabledForTest(false);
		std::array<uint16_t, 4> factors { half(1), half(1), half(1), half(1) };
		auto result = drawDomain(rig,
			pipeline(rig, "countTriangle", Indium::TessellationPartitionMode::Integer),
			factors.data(), sizeof(factors), 3);
		report(querySaysNo && namedError && result.count == 3,
			"missing tessellationShader reports no capability, names the feature at pipeline creation, and restores read-back");
	}

	bool close(float a, float b) {
		return std::fabs(a - b) < 0.0001f;
	}

	size_t onCoordinate(const DomainResult& result, size_t component, float value) {
		return std::count_if(result.coordinates.begin(), result.coordinates.end(), [&](const auto& coordinate) {
			return close(coordinate[component], value);
		});
	}

	std::vector<float> distinctInterior(const DomainResult& result, size_t component) {
		std::vector<float> values;
		for (const auto& coordinate: result.coordinates) {
			if (coordinate[0] <= 0.0001f || coordinate[0] >= 0.9999f
				|| coordinate[1] <= 0.0001f || coordinate[1] >= 0.9999f) continue;
			if (std::none_of(values.begin(), values.end(), [&](float value) { return close(value, coordinate[component]); })) {
				values.push_back(coordinate[component]);
			}
		}
		return values;
	}

	void asymmetricFactors(Rig& rig) {
		auto triangle = pipeline(rig, "countTriangle", Indium::TessellationPartitionMode::Integer);
		std::array<uint16_t, 4> triangleFactors { half(1), half(2), half(3), half(5) };
		auto triangleResult = drawDomain(rig, triangle, triangleFactors.data(), sizeof(triangleFactors), 3);
		for (size_t edge = 0; edge < 3; ++edge) {
			report(onCoordinate(triangleResult, edge, 0.0f) == edge + 2,
				"triangle factor " + std::to_string(edge) + " controls the edge where coordinate "
				+ std::to_string(edge) + " is zero");
		}
		report(std::count_if(triangleResult.coordinates.begin(), triangleResult.coordinates.end(), [](const auto& coordinate) {
			return coordinate[0] > 0.0001f && coordinate[1] > 0.0001f && coordinate[2] > 0.0001f;
		}) != 0, "triangle inside factor 5 produces interior domain points");

		auto quad = pipeline(rig, "countQuad", Indium::TessellationPartitionMode::Integer);
		std::array<uint16_t, 6> quadFactors { half(1), half(2), half(3), half(5), half(4), half(6) };
		auto quadResult = drawDomain(rig, quad, quadFactors.data(), sizeof(quadFactors), 4);
		const std::array<size_t, 4> boundaryCounts {
			onCoordinate(quadResult, 0, 0.0f), onCoordinate(quadResult, 1, 0.0f),
			onCoordinate(quadResult, 0, 1.0f), onCoordinate(quadResult, 1, 1.0f),
		};
		for (size_t edge = 0; edge < boundaryCounts.size(); ++edge) {
			report(boundaryCounts[edge] == std::array<size_t, 4> { 2, 3, 4, 6 }[edge],
				"quad factor " + std::to_string(edge) + " controls its documented u0, v0, u1, v1 edge");
		}
		auto u = distinctInterior(quadResult, 0);
		auto v = distinctInterior(quadResult, 1);
		report(u.size() == 3, "quad inside factor 0 makes three interior u coordinates from four segments");
		report(v.size() == 5, "quad inside factor 1 makes five interior v coordinates from six segments");
	}

	const char* stepName(Indium::TessellationFactorStepFunction step) {
		switch (step) {
			case Indium::TessellationFactorStepFunction::Constant: return "constant";
			case Indium::TessellationFactorStepFunction::PerPatch: return "per patch";
			case Indium::TessellationFactorStepFunction::PerInstance: return "per instance";
			case Indium::TessellationFactorStepFunction::PerPatchAndPerInstance: return "per patch and instance";
		}
		return "unknown";
	}

	void patchFactorSelection(Rig& rig) {
		for (auto step: { Indium::TessellationFactorStepFunction::Constant,
			Indium::TessellationFactorStepFunction::PerPatch,
			Indium::TessellationFactorStepFunction::PerInstance,
			Indium::TessellationFactorStepFunction::PerPatchAndPerInstance }) {
			for (bool indexed: { false, true }) for (bool indirect: { false, true })
				for (bool patchIndex: { false, true }) for (uint32_t patchStart: { 0u, 2u }) {
				auto state = pipeline(rig, "countTriangle", Indium::TessellationPartitionMode::Integer, step,
					std::nullopt, indexed ? Indium::TessellationControlPointIndexType::UInt32
						: Indium::TessellationControlPointIndexType::None);
				std::array<uint16_t, 6 * 4> factors {};
				const size_t record = step == Indium::TessellationFactorStepFunction::PerPatch
					|| step == Indium::TessellationFactorStepFunction::PerPatchAndPerInstance ? patchStart : 0;
				for (size_t component = 0; component < 4; ++component) factors[record * 4 + component] = half(1);
				auto factorBuffer = rig.device->newBuffer(factors.data(), sizeof(factors), Indium::ResourceOptions::StorageModeShared);
				auto countBuffer = rig.device->newBuffer(sizeof(uint32_t), Indium::ResourceOptions::StorageModeShared);
				auto coordinateBuffer = rig.device->newBuffer(16 * sizeof(std::array<float, 4>), Indium::ResourceOptions::StorageModeShared);
				std::memset(countBuffer->contents(), 0, countBuffer->length());
				std::array<uint32_t, 6> patchIndices { 5, 4, 3, 2, 1, 0 };
				auto patchBuffer = patchIndex ? rig.device->newBuffer(patchIndices.data(), sizeof(patchIndices),
					Indium::ResourceOptions::StorageModeShared) : nullptr;
				std::array<uint32_t, 18> controlIndices {};
				for (size_t i = 0; i < controlIndices.size(); ++i) controlIndices[i] = i;
				auto controlBuffer = indexed ? rig.device->newBuffer(controlIndices.data(), sizeof(controlIndices),
					Indium::ResourceOptions::StorageModeShared) : nullptr;
				std::array<uint32_t, 4> arguments { 1, 1, patchStart, 0 };
				auto indirectBuffer = rig.device->newBuffer(arguments.data(), sizeof(arguments), Indium::ResourceOptions::StorageModeShared);
				auto commands = rig.queue->commandBuffer();
				auto encoder = commands->renderCommandEncoder(renderPass(rig));
				encoder->setRenderPipelineState(state);
				encoder->setVertexBuffer(countBuffer, 0, 0);
				encoder->setVertexBuffer(coordinateBuffer, 0, 1);
				encoder->setTessellationFactorBuffer(factorBuffer, 0, sizeof(factors));
				if (indexed && indirect) {
					encoder->drawIndexedPatches(3, patchBuffer, 0, controlBuffer, 0, indirectBuffer, 0);
				} else if (indexed) {
					encoder->drawIndexedPatches(3, patchStart, 1, patchBuffer, 0, controlBuffer, 0, 1, 0);
				} else if (indirect) {
					encoder->drawPatches(3, patchBuffer, 0, indirectBuffer, 0);
				} else {
					encoder->drawPatches(3, patchStart, 1, patchBuffer, 0, 1, 0);
				}
				encoder->endEncoding();
				commands->commit();
				commands->waitUntilCompleted();
				const std::string form = indexed ? indirect ? "indexed indirect" : "indexed direct"
					: indirect ? "indirect" : "direct";
				report(*static_cast<const uint32_t*>(countBuffer->contents()) == 3,
					std::string(stepName(step)) + " factors select "
					+ (record ? "patch number plus patchStart" : "record zero") + " for " + form
					+ (patchIndex ? " with" : " without") + " a patch index, first patch " + std::to_string(patchStart));
			}
		}
	}

	uint32_t floatBits(float value) {
		uint32_t result;
		std::memcpy(&result, &value, sizeof(result));
		return result;
	}

	void patchIdentityCases(Rig& rig) {
		Indium::VertexDescriptor vertex;
		vertex.attributes[0] = { Indium::VertexFormat::Float4, 0, 0 };
		vertex.attributes[1] = { Indium::VertexFormat::Float4, 0, 1 };
		vertex.layouts[0] = { 4 * sizeof(float), Indium::VertexStepFunction::PerPatchControlPoint, 1 };
		vertex.layouts[1] = { 4 * sizeof(float), Indium::VertexStepFunction::PerPatch, 1 };
		std::array<std::array<float, 4>, 18> controlPoints {};
		for (size_t i = 0; i < controlPoints.size(); ++i) controlPoints[i].fill(100.0f + i);
		std::array<std::array<float, 4>, 6> patches {};
		for (size_t i = 0; i < patches.size(); ++i) patches[i].fill(200.0f + i);
		std::array<uint32_t, 6> patchIndices { 5, 3, 4, 2, 1, 0 };
		std::array<uint32_t, 18> controlIndices {};
		for (size_t i = 0; i < controlIndices.size(); ++i) controlIndices[i] = controlIndices.size() - i - 1;
		for (bool indexed: { false, true }) for (bool indirect: { false, true })
			for (bool patchIndex: { false, true }) for (uint32_t patchStart: { 0u, 2u }) {
			auto state = pipeline(rig, "inspectPatch", Indium::TessellationPartitionMode::Integer,
				Indium::TessellationFactorStepFunction::PerPatch, vertex,
				indexed ? Indium::TessellationControlPointIndexType::UInt32 : Indium::TessellationControlPointIndexType::None);
			std::array<uint16_t, 6 * 4> factors {};
			for (size_t component = 0; component < 4; ++component) factors[patchStart * 4 + component] = half(1);
			auto factorBuffer = rig.device->newBuffer(factors.data(), sizeof(factors), Indium::ResourceOptions::StorageModeShared);
			auto controlPointBuffer = rig.device->newBuffer(controlPoints.data(), sizeof(controlPoints), Indium::ResourceOptions::StorageModeShared);
			auto patchDataBuffer = rig.device->newBuffer(patches.data(), sizeof(patches), Indium::ResourceOptions::StorageModeShared);
			auto patchBuffer = patchIndex ? rig.device->newBuffer(patchIndices.data(), sizeof(patchIndices),
				Indium::ResourceOptions::StorageModeShared) : nullptr;
			auto controlIndexBuffer = indexed ? rig.device->newBuffer(controlIndices.data(), sizeof(controlIndices),
				Indium::ResourceOptions::StorageModeShared) : nullptr;
			std::array<uint32_t, 4> arguments { 1, 1, patchStart, 0 };
			auto indirectBuffer = rig.device->newBuffer(arguments.data(), sizeof(arguments), Indium::ResourceOptions::StorageModeShared);
			auto outputBuffer = rig.device->newBuffer(3 * sizeof(std::array<uint32_t, 4>), Indium::ResourceOptions::StorageModeShared);
			std::memset(outputBuffer->contents(), 0, outputBuffer->length());
			auto commands = rig.queue->commandBuffer();
			auto encoder = commands->renderCommandEncoder(renderPass(rig));
			encoder->setRenderPipelineState(state);
			encoder->setVertexBuffer(controlPointBuffer, 0, 0);
			encoder->setVertexBuffer(patchDataBuffer, 0, 1);
			encoder->setVertexBuffer(outputBuffer, 0, 10);
			encoder->setTessellationFactorBuffer(factorBuffer, 0, 0);
			if (indexed && indirect) encoder->drawIndexedPatches(3, patchBuffer, 0, controlIndexBuffer, 0, indirectBuffer, 0);
			else if (indexed) encoder->drawIndexedPatches(3, patchStart, 1, patchBuffer, 0, controlIndexBuffer, 0, 1, 0);
			else if (indirect) encoder->drawPatches(3, patchBuffer, 0, indirectBuffer, 0);
			else encoder->drawPatches(3, patchStart, 1, patchBuffer, 0, 1, 0);
			encoder->endEncoding();
			commands->commit();
			commands->waitUntilCompleted();
			const uint32_t selectedPatch = patchIndex ? patchIndices[patchStart] : patchStart;
			const uint32_t linearControl = selectedPatch * 3;
			const uint32_t selectedControl = indexed ? controlIndices[linearControl] : linearControl;
			auto output = static_cast<const std::array<uint32_t, 4>*>(outputBuffer->contents());
			const bool correct = output[0][0] == floatBits(controlPoints[selectedControl][0])
				&& output[1][0] == floatBits(patches[selectedPatch][0]) && output[2][0] == selectedPatch;
			const std::string form = indexed ? indirect ? "indexed indirect" : "indexed direct"
				: indirect ? "indirect" : "direct";
			report(correct, form + (patchIndex ? " patch index value" : " patch position")
				+ " selects control-point and per-patch data and patch_id, first patch " + std::to_string(patchStart)
				+ " (got " + std::to_string(output[0][0]) + ", " + std::to_string(output[1][0]) + ", "
				+ std::to_string(output[2][0]) + ")");
		}
	}

	Indium::VertexDescriptor inspectVertexDescriptor() {
		Indium::VertexDescriptor vertex;
		vertex.attributes[0] = { Indium::VertexFormat::Float4, 0, 0 };
		vertex.attributes[1] = { Indium::VertexFormat::Float4, 0, 1 };
		vertex.layouts[0] = { 4 * sizeof(float), Indium::VertexStepFunction::PerPatchControlPoint, 1 };
		vertex.layouts[1] = { 4 * sizeof(float), Indium::VertexStepFunction::PerPatch, 1 };
		return vertex;
	}

	void gpuWrittenInputs(Rig& rig) {
		auto state = pipeline(rig, "inspectPatch", Indium::TessellationPartitionMode::Integer,
			Indium::TessellationFactorStepFunction::Constant, inspectVertexDescriptor(),
			Indium::TessellationControlPointIndexType::UInt32);
		auto prepare = rig.device->newComputePipelineState(rig.library->newFunction("preparePatchInputs"));
		auto controlPoints = rig.device->newBuffer(3 * sizeof(std::array<float, 4>), Indium::ResourceOptions::StorageModeShared);
		auto controlIndices = rig.device->newBuffer(3 * sizeof(uint32_t), Indium::ResourceOptions::StorageModeShared);
		auto indirect = rig.device->newBuffer(4 * sizeof(uint32_t), Indium::ResourceOptions::StorageModeShared);
		std::memset(controlPoints->contents(), 0, controlPoints->length());
		std::memset(controlIndices->contents(), 0, controlIndices->length());
		std::memset(indirect->contents(), 0, indirect->length());
		std::array<float, 4> patch { 200, 200, 200, 200 };
		auto patchData = rig.device->newBuffer(patch.data(), sizeof(patch), Indium::ResourceOptions::StorageModeShared);
		std::array<uint16_t, 4> factors { half(1), half(1), half(1), half(1) };
		auto factorBuffer = rig.device->newBuffer(factors.data(), sizeof(factors), Indium::ResourceOptions::StorageModeShared);
		auto output = rig.device->newBuffer(3 * sizeof(std::array<uint32_t, 4>), Indium::ResourceOptions::StorageModeShared);
		std::memset(output->contents(), 0, output->length());
		auto commands = rig.queue->commandBuffer();
		auto compute = commands->computeCommandEncoder();
		compute->setComputePipelineState(prepare);
		compute->setBuffer(controlPoints, 0, 0);
		compute->setBuffer(controlIndices, 0, 1);
		compute->setBuffer(indirect, 0, 2);
		compute->dispatchThreads({ 1, 1, 1 }, { 1, 1, 1 });
		compute->endEncoding();
		auto render = commands->renderCommandEncoder(renderPass(rig));
		render->setRenderPipelineState(state);
		render->setVertexBuffer(controlPoints, 0, 0);
		render->setVertexBuffer(patchData, 0, 1);
		render->setVertexBuffer(output, 0, 10);
		render->setTessellationFactorBuffer(factorBuffer, 0, 0);
		render->drawIndexedPatches(3, nullptr, 0, controlIndices, 0, indirect, 0);
		render->endEncoding();
		commands->commit();
		commands->waitUntilCompleted();
		auto words = static_cast<const std::array<uint32_t, 4>*>(output->contents());
		report(words[0][0] == floatBits(25.0f) && words[1][0] == floatBits(200.0f),
			"kernel-written control points, control-point indices and indirect arguments are visible to a later render encoder");

		auto blitState = pipeline(rig, "inspectPatch", Indium::TessellationPartitionMode::Integer,
			Indium::TessellationFactorStepFunction::Constant, inspectVertexDescriptor());
		std::array<std::array<float, 4>, 3> sourceValues {};
		for (size_t i = 0; i < sourceValues.size(); ++i) sourceValues[i].fill(31.0f + i);
		auto source = rig.device->newBuffer(sourceValues.data(), sizeof(sourceValues), Indium::ResourceOptions::StorageModeShared);
		auto copied = rig.device->newBuffer(sizeof(sourceValues), Indium::ResourceOptions::StorageModeShared);
		std::memset(copied->contents(), 0, copied->length());
		std::memset(output->contents(), 0, output->length());
		commands = rig.queue->commandBuffer();
		auto blit = commands->blitCommandEncoder();
		blit->copy(source, 0, copied, 0, sizeof(sourceValues));
		blit->endEncoding();
		render = commands->renderCommandEncoder(renderPass(rig));
		render->setRenderPipelineState(blitState);
		render->setVertexBuffer(copied, 0, 0);
		render->setVertexBuffer(patchData, 0, 1);
		render->setVertexBuffer(output, 0, 10);
		render->setTessellationFactorBuffer(factorBuffer, 0, 0);
		render->drawPatches(3, 0, 1, nullptr, 0, 1, 0);
		render->endEncoding();
		commands->commit();
		commands->waitUntilCompleted();
		words = static_cast<const std::array<uint32_t, 4>*>(output->contents());
		report(words[0][0] == floatBits(31.0f), "blit-written control points are visible to a later render encoder");
	}

	enum class FormatFamily { Float, UInt, Int };
	struct FormatCase {
		Indium::VertexFormat format;
		const char* name;
		size_t size;
		FormatFamily family;
	};

	const std::array formatCases {
		FormatCase { Indium::VertexFormat::UChar2, "UChar2", 2, FormatFamily::UInt },
		FormatCase { Indium::VertexFormat::UChar3, "UChar3", 3, FormatFamily::UInt },
		FormatCase { Indium::VertexFormat::UChar4, "UChar4", 4, FormatFamily::UInt },
		FormatCase { Indium::VertexFormat::Char2, "Char2", 2, FormatFamily::Int },
		FormatCase { Indium::VertexFormat::Char3, "Char3", 3, FormatFamily::Int },
		FormatCase { Indium::VertexFormat::Char4, "Char4", 4, FormatFamily::Int },
		FormatCase { Indium::VertexFormat::UChar2Normalized, "UChar2Normalized", 2, FormatFamily::Float },
		FormatCase { Indium::VertexFormat::UChar3Normalized, "UChar3Normalized", 3, FormatFamily::Float },
		FormatCase { Indium::VertexFormat::UChar4Normalized, "UChar4Normalized", 4, FormatFamily::Float },
		FormatCase { Indium::VertexFormat::Char2Normalized, "Char2Normalized", 2, FormatFamily::Float },
		FormatCase { Indium::VertexFormat::Char3Normalized, "Char3Normalized", 3, FormatFamily::Float },
		FormatCase { Indium::VertexFormat::Char4Normalized, "Char4Normalized", 4, FormatFamily::Float },
		FormatCase { Indium::VertexFormat::UShort2, "UShort2", 4, FormatFamily::UInt },
		FormatCase { Indium::VertexFormat::UShort3, "UShort3", 6, FormatFamily::UInt },
		FormatCase { Indium::VertexFormat::UShort4, "UShort4", 8, FormatFamily::UInt },
		FormatCase { Indium::VertexFormat::Short2, "Short2", 4, FormatFamily::Int },
		FormatCase { Indium::VertexFormat::Short3, "Short3", 6, FormatFamily::Int },
		FormatCase { Indium::VertexFormat::Short4, "Short4", 8, FormatFamily::Int },
		FormatCase { Indium::VertexFormat::UShort2Normalized, "UShort2Normalized", 4, FormatFamily::Float },
		FormatCase { Indium::VertexFormat::UShort3Normalized, "UShort3Normalized", 6, FormatFamily::Float },
		FormatCase { Indium::VertexFormat::UShort4Normalized, "UShort4Normalized", 8, FormatFamily::Float },
		FormatCase { Indium::VertexFormat::Short2Normalized, "Short2Normalized", 4, FormatFamily::Float },
		FormatCase { Indium::VertexFormat::Short3Normalized, "Short3Normalized", 6, FormatFamily::Float },
		FormatCase { Indium::VertexFormat::Short4Normalized, "Short4Normalized", 8, FormatFamily::Float },
		FormatCase { Indium::VertexFormat::Half2, "Half2", 4, FormatFamily::Float },
		FormatCase { Indium::VertexFormat::Half3, "Half3", 6, FormatFamily::Float },
		FormatCase { Indium::VertexFormat::Half4, "Half4", 8, FormatFamily::Float },
		FormatCase { Indium::VertexFormat::Float, "Float", 4, FormatFamily::Float },
		FormatCase { Indium::VertexFormat::Float2, "Float2", 8, FormatFamily::Float },
		FormatCase { Indium::VertexFormat::Float3, "Float3", 12, FormatFamily::Float },
		FormatCase { Indium::VertexFormat::Float4, "Float4", 16, FormatFamily::Float },
		FormatCase { Indium::VertexFormat::Int, "Int", 4, FormatFamily::Int },
		FormatCase { Indium::VertexFormat::Int2, "Int2", 8, FormatFamily::Int },
		FormatCase { Indium::VertexFormat::Int3, "Int3", 12, FormatFamily::Int },
		FormatCase { Indium::VertexFormat::Int4, "Int4", 16, FormatFamily::Int },
		FormatCase { Indium::VertexFormat::UInt, "UInt", 4, FormatFamily::UInt },
		FormatCase { Indium::VertexFormat::UInt2, "UInt2", 8, FormatFamily::UInt },
		FormatCase { Indium::VertexFormat::UInt3, "UInt3", 12, FormatFamily::UInt },
		FormatCase { Indium::VertexFormat::UInt4, "UInt4", 16, FormatFamily::UInt },
		FormatCase { Indium::VertexFormat::Int1010102Normalized, "Int1010102Normalized", 4, FormatFamily::Float },
		FormatCase { Indium::VertexFormat::UInt1010102Normalized, "UInt1010102Normalized", 4, FormatFamily::Float },
		FormatCase { Indium::VertexFormat::UChar4Normalized_BGRA, "UChar4Normalized_BGRA", 4, FormatFamily::Float },
		FormatCase { Indium::VertexFormat::UChar, "UChar", 1, FormatFamily::UInt },
		FormatCase { Indium::VertexFormat::Char, "Char", 1, FormatFamily::Int },
		FormatCase { Indium::VertexFormat::UCharNormalized, "UCharNormalized", 1, FormatFamily::Float },
		FormatCase { Indium::VertexFormat::CharNormalized, "CharNormalized", 1, FormatFamily::Float },
		FormatCase { Indium::VertexFormat::UShort, "UShort", 2, FormatFamily::UInt },
		FormatCase { Indium::VertexFormat::Short, "Short", 2, FormatFamily::Int },
		FormatCase { Indium::VertexFormat::UShortNormalized, "UShortNormalized", 2, FormatFamily::Float },
		FormatCase { Indium::VertexFormat::ShortNormalized, "ShortNormalized", 2, FormatFamily::Float },
		FormatCase { Indium::VertexFormat::Half, "Half", 2, FormatFamily::Float },
	};

	const char* familyName(FormatFamily family) {
		switch (family) {
			case FormatFamily::Float: return "Float";
			case FormatFamily::UInt: return "UInt";
			case FormatFamily::Int: return "Int";
		}
		return "";
	}

	void vertexFormats(Rig& rig) {
		std::array<uint16_t, 4> factors { half(1), half(1), half(1), half(1) };
		auto factorBuffer = rig.device->newBuffer(factors.data(), sizeof(factors), Indium::ResourceOptions::StorageModeShared);
		for (const auto& test: formatCases) {
			Indium::VertexDescriptor ordinaryVertex;
			ordinaryVertex.attributes[0] = { test.format, 0, 0 };
			ordinaryVertex.attributes[1] = { test.format, 0, 1 };
			ordinaryVertex.layouts[0] = { test.size, Indium::VertexStepFunction::PerVertex, 1 };
			ordinaryVertex.layouts[1] = { test.size, Indium::VertexStepFunction::Constant, 1 };
			Indium::VertexDescriptor patchVertex = ordinaryVertex;
			patchVertex.layouts[0].stepFunction = Indium::VertexStepFunction::PerPatchControlPoint;
			patchVertex.layouts[1].stepFunction = Indium::VertexStepFunction::PerPatch;
			const std::string family = familyName(test.family);
			auto ordinaryState = pipeline(rig, ("ordinary" + family).c_str(), Indium::TessellationPartitionMode::Integer,
				Indium::TessellationFactorStepFunction::Constant, ordinaryVertex);
			auto patchState = pipeline(rig, ("patch" + family).c_str(), Indium::TessellationPartitionMode::Integer,
				Indium::TessellationFactorStepFunction::Constant, patchVertex);
			std::vector<uint8_t> control(test.size * 3), patch(test.size);
			for (size_t i = 0; i < control.size(); ++i) control[i] = static_cast<uint8_t>(0x11 + i * 7);
			for (size_t i = 0; i < patch.size(); ++i) patch[i] = static_cast<uint8_t>(0x91 + i * 5);
			auto controlBuffer = rig.device->newBuffer(control.data(), control.size(), Indium::ResourceOptions::StorageModeShared);
			auto patchBuffer = rig.device->newBuffer(patch.data(), patch.size(), Indium::ResourceOptions::StorageModeShared);
			auto ordinaryOutput = rig.device->newBuffer(6 * sizeof(std::array<uint32_t, 4>), Indium::ResourceOptions::StorageModeShared);
			auto patchOutput = rig.device->newBuffer(6 * sizeof(std::array<uint32_t, 4>), Indium::ResourceOptions::StorageModeShared);
			std::memset(ordinaryOutput->contents(), 0, ordinaryOutput->length());
			std::memset(patchOutput->contents(), 0xff, patchOutput->length());
			auto commands = rig.queue->commandBuffer();
			auto ordinaryEncoder = commands->renderCommandEncoder(renderPass(rig));
			ordinaryEncoder->setRenderPipelineState(ordinaryState);
			ordinaryEncoder->setVertexBuffer(controlBuffer, 0, 0);
			ordinaryEncoder->setVertexBuffer(patchBuffer, 0, 1);
			ordinaryEncoder->setVertexBuffer(ordinaryOutput, 0, 10);
			ordinaryEncoder->drawPrimitives(Indium::PrimitiveType::Triangle, 0, 3, 1, 0);
			ordinaryEncoder->endEncoding();
			auto patchEncoder = commands->renderCommandEncoder(renderPass(rig));
			patchEncoder->setRenderPipelineState(patchState);
			patchEncoder->setVertexBuffer(controlBuffer, 0, 0);
			patchEncoder->setVertexBuffer(patchBuffer, 0, 1);
			patchEncoder->setVertexBuffer(patchOutput, 0, 10);
			patchEncoder->setTessellationFactorBuffer(factorBuffer, 0, 0);
			patchEncoder->drawPatches(3, 0, 1, nullptr, 0, 1, 0);
			patchEncoder->endEncoding();
			commands->commit();
			commands->waitUntilCompleted();
			const auto ordinaryWords = static_cast<const uint32_t*>(ordinaryOutput->contents());
			const auto patchWords = static_cast<const uint32_t*>(patchOutput->contents());
			// A normalized format's value may differ in its last bit: a patch attribute is converted in the shader,
			// the ordinary one by the vertex fetch.
			const bool normalized = std::strstr(test.name, "Normalized") != nullptr;
			const auto same = [&](uint32_t a, uint32_t b) { return a == b || (normalized && (a > b ? a - b : b - a) <= 1); };
			size_t difference = 0;
			while (difference < ordinaryOutput->length() / sizeof(uint32_t)
				&& same(ordinaryWords[difference], patchWords[difference])) ++difference;
			const bool equal = difference == ordinaryOutput->length() / sizeof(uint32_t);
			report(equal, std::string(test.name) + " control-point and per-patch attributes match ordinary vertex fetch"
				+ (equal ? "" : " at word " + std::to_string(difference) + ": "
					+ std::to_string(ordinaryWords[difference]) + " != " + std::to_string(patchWords[difference])));
		}
	}

	void changedAndReleasedFactors(Rig& rig) {
		auto state = pipeline(rig, "countTriangle", Indium::TessellationPartitionMode::Integer);
		std::array<uint16_t, 4> one { half(1), half(1), half(1), half(1) };
		std::array<uint16_t, 4> two { half(2), half(2), half(2), half(2) };
		auto oneBuffer = rig.device->newBuffer(one.data(), sizeof(one), Indium::ResourceOptions::StorageModeShared);
		auto twoBuffer = rig.device->newBuffer(two.data(), sizeof(two), Indium::ResourceOptions::StorageModeShared);
		auto count = rig.device->newBuffer(sizeof(uint32_t), Indium::ResourceOptions::StorageModeShared);
		auto coordinates = rig.device->newBuffer(32 * sizeof(std::array<float, 4>), Indium::ResourceOptions::StorageModeShared);
		auto bind = [&](Indium::RenderCommandEncoder& encoder) {
			encoder.setRenderPipelineState(state);
			encoder.setVertexBuffer(count, 0, 0);
			encoder.setVertexBuffer(coordinates, 0, 1);
		};
		std::memset(count->contents(), 0, count->length());
		auto commands = rig.queue->commandBuffer();
		auto encoder = commands->renderCommandEncoder(renderPass(rig));
		bind(*encoder);
		encoder->setTessellationFactorBuffer(oneBuffer, 0, 0);
		encoder->drawPatches(3, 0, 1, nullptr, 0, 1, 0);
		encoder->setTessellationFactorBuffer(twoBuffer, 0, 0);
		encoder->drawPatches(3, 0, 1, nullptr, 0, 1, 0);
		encoder->endEncoding();
		commands->commit();
		commands->waitUntilCompleted();
		report(*static_cast<const uint32_t*>(count->contents()) == 10,
			"factor-buffer changes between two draws of one encoder select both records");

		std::memset(count->contents(), 0, count->length());
		commands = rig.queue->commandBuffer();
		for (const auto& factor: { oneBuffer, twoBuffer }) {
			encoder = commands->renderCommandEncoder(renderPass(rig));
			bind(*encoder);
			encoder->setTessellationFactorBuffer(factor, 0, 0);
			encoder->drawPatches(3, 0, 1, nullptr, 0, 1, 0);
			encoder->endEncoding();
		}
		commands->commit();
		commands->waitUntilCompleted();
		report(*static_cast<const uint32_t*>(count->contents()) == 10,
			"factor-buffer changes between two encoders of one command buffer select both records");

		std::memset(count->contents(), 0, count->length());
		commands = rig.queue->commandBuffer();
		encoder = commands->renderCommandEncoder(renderPass(rig));
		bind(*encoder);
		auto released = rig.device->newBuffer(one.data(), sizeof(one), Indium::ResourceOptions::StorageModeShared);
		encoder->setTessellationFactorBuffer(released, 0, 0);
		encoder->drawPatches(3, 0, 1, nullptr, 0, 1, 0);
		released.reset();
		encoder->endEncoding();
		commands->commit();
		commands->waitUntilCompleted();
		report(*static_cast<const uint32_t*>(count->contents()) == 3,
			"an application release after encoding does not end the factor buffer's command-buffer lifetime");
	}

	void outOfBoundsInputs(Rig& rig) {
		Indium::VertexDescriptor ordinaryVertex;
		ordinaryVertex.attributes[0] = { Indium::VertexFormat::Float4, 0, 0 };
		ordinaryVertex.attributes[1] = { Indium::VertexFormat::Float4, 0, 1 };
		ordinaryVertex.layouts[0] = { 4 * sizeof(float), Indium::VertexStepFunction::PerVertex, 1 };
		ordinaryVertex.layouts[1] = { 4 * sizeof(float), Indium::VertexStepFunction::Constant, 1 };
		Indium::VertexDescriptor patchVertex = ordinaryVertex;
		patchVertex.layouts[0].stepFunction = Indium::VertexStepFunction::PerPatchControlPoint;
		patchVertex.layouts[1].stepFunction = Indium::VertexStepFunction::PerPatch;
		auto ordinaryState = pipeline(rig, "ordinaryFloat", Indium::TessellationPartitionMode::Integer,
			Indium::TessellationFactorStepFunction::Constant, ordinaryVertex);
		auto patchState = pipeline(rig, "patchFloat", Indium::TessellationPartitionMode::Integer,
			Indium::TessellationFactorStepFunction::Constant, patchVertex);
		std::array<float, 4> oneControl { 7, 8, 9, 10 }, patchValue { 11, 12, 13, 14 };
		auto shortControl = rig.device->newBuffer(oneControl.data(), sizeof(oneControl), Indium::ResourceOptions::StorageModeShared);
		auto patchData = rig.device->newBuffer(patchValue.data(), sizeof(patchValue), Indium::ResourceOptions::StorageModeShared);
		auto ordinaryOutput = rig.device->newBuffer(6 * sizeof(std::array<uint32_t, 4>), Indium::ResourceOptions::StorageModeShared);
		auto patchOutput = rig.device->newBuffer(6 * sizeof(std::array<uint32_t, 4>), Indium::ResourceOptions::StorageModeShared);
		std::memset(ordinaryOutput->contents(), 0, ordinaryOutput->length());
		std::memset(patchOutput->contents(), 0xff, patchOutput->length());
		std::array<uint16_t, 4> factors { half(1), half(1), half(1), half(1) };
		auto factorBuffer = rig.device->newBuffer(factors.data(), sizeof(factors), Indium::ResourceOptions::StorageModeShared);
		auto commands = rig.queue->commandBuffer();
		auto ordinary = commands->renderCommandEncoder(renderPass(rig));
		ordinary->setRenderPipelineState(ordinaryState);
		ordinary->setVertexBuffer(shortControl, 0, 0);
		ordinary->setVertexBuffer(patchData, 0, 1);
		ordinary->setVertexBuffer(ordinaryOutput, 0, 10);
		ordinary->drawPrimitives(Indium::PrimitiveType::Triangle, 0, 3, 1, 0);
		ordinary->endEncoding();
		auto patchEncoder = commands->renderCommandEncoder(renderPass(rig));
		patchEncoder->setRenderPipelineState(patchState);
		patchEncoder->setVertexBuffer(shortControl, 0, 0);
		patchEncoder->setVertexBuffer(patchData, 0, 1);
		patchEncoder->setVertexBuffer(patchOutput, 0, 10);
		patchEncoder->setTessellationFactorBuffer(factorBuffer, 0, 0);
		patchEncoder->drawPatches(3, 0, 1, nullptr, 0, 1, 0);
		patchEncoder->endEncoding();
		commands->commit();
		commands->waitUntilCompleted();
		report(std::memcmp(ordinaryOutput->contents(), patchOutput->contents(), ordinaryOutput->length()) == 0,
			"past-end control-point attributes return the ordinary vertex fetch value without a device fault");

		patchState = pipeline(rig, "patchFloat", Indium::TessellationPartitionMode::Integer,
			Indium::TessellationFactorStepFunction::Constant, patchVertex,
			Indium::TessellationControlPointIndexType::UInt32);
		std::array<std::array<float, 4>, 3> controls { oneControl,
			std::array<float, 4> { 17, 18, 19, 20 }, std::array<float, 4> { 27, 28, 29, 30 } };
		auto controlsBuffer = rig.device->newBuffer(controls.data(), sizeof(controls), Indium::ResourceOptions::StorageModeShared);
		uint32_t onlyIndex = 2;
		auto shortIndices = rig.device->newBuffer(&onlyIndex, sizeof(onlyIndex), Indium::ResourceOptions::StorageModeShared);
		std::memset(ordinaryOutput->contents(), 0, ordinaryOutput->length());
		std::memset(patchOutput->contents(), 0, patchOutput->length());
		commands = rig.queue->commandBuffer();
		ordinary = commands->renderCommandEncoder(renderPass(rig));
		ordinary->setRenderPipelineState(ordinaryState);
		ordinary->setVertexBuffer(controlsBuffer, 0, 0);
		ordinary->setVertexBuffer(patchData, 0, 1);
		ordinary->setVertexBuffer(ordinaryOutput, 0, 10);
		ordinary->drawIndexedPrimitives(Indium::PrimitiveType::Triangle, 3, Indium::IndexType::UInt32,
			shortIndices, 0, 1, 0, 0);
		ordinary->endEncoding();
		patchEncoder = commands->renderCommandEncoder(renderPass(rig));
		patchEncoder->setRenderPipelineState(patchState);
		patchEncoder->setVertexBuffer(controlsBuffer, 0, 0);
		patchEncoder->setVertexBuffer(patchData, 0, 1);
		patchEncoder->setVertexBuffer(patchOutput, 0, 10);
		patchEncoder->setTessellationFactorBuffer(factorBuffer, 0, 0);
		patchEncoder->drawIndexedPatches(3, 0, 1, nullptr, 0, shortIndices, 0, 1, 0);
		patchEncoder->endEncoding();
		commands->commit();
		commands->waitUntilCompleted();
		auto ordinaryWords = static_cast<const std::array<uint32_t, 4>*>(ordinaryOutput->contents());
		auto patchWords = static_cast<const std::array<uint32_t, 4>*>(patchOutput->contents());
		const bool indexValue = patchWords[0][0] == ordinaryWords[4][0]
			&& patchWords[2][0] == ordinaryWords[0][0] && patchWords[4][0] == ordinaryWords[0][0];
		report(indexValue, "past-end control-point indices return the ordinary indexed-draw value without a device fault");
	}
}

int main() {
	Indium::init(nullptr, 0, false);
	{
		auto devices = Indium::copyAllDevices();
		if (devices.empty()) {
			std::puts("SKIP no device");
			Indium::finit();
			return 0;
		}
		Rig rig;
		rig.device = Indium::createSystemDefaultDevice();
		bool polling = true;
		std::thread thread([&] { while (polling) rig.device->pollEvents(UINT64_MAX); });
		rig.queue = rig.device->newCommandQueue();
		std::string error;
		rig.library = rig.device->newLibrary(tess_more, tess_more_len, reflection(), &error);
		report(rig.library != nullptr, "proof library loads: " + error);
		if (rig.library) {
			auto descriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::RGBA8Unorm, 8, 8, false);
			descriptor.usage = Indium::TextureUsage::RenderTarget;
			rig.target = rig.device->newTexture(descriptor);
			unavailableFeature(rig);
			domainCounts(rig);
			asymmetricFactors(rig);
			patchFactorSelection(rig);
			patchIdentityCases(rig);
			gpuWrittenInputs(rig);
			vertexFormats(rig);
			changedAndReleasedFactors(rig);
			outOfBoundsInputs(rig);
		}
		polling = false;
		rig.device->wakeupEventLoop();
		thread.join();
	}
	Indium::finit();
	return failures ? 1 : 0;
}
