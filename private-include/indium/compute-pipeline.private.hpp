#pragma once

#include <indium/compute-pipeline.hpp>
#include <indium/pipeline.private.hpp>
#include <indium/sha256.private.hpp>

#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

namespace Indium {
	class PrivateDevice;

	/**
	 * A Vulkan compute pipeline made for one set of dispatch parameters. It is destroyed when the last owner lets it
	 * go: a pipeline state that keeps it for later dispatches, or an encoder whose commands may still use it. Pipeline
	 * states made from the same code share it (see SharedComputePipelines).
	 */
	class ComputePipelineVariant {
	private:
		std::shared_ptr<PrivateDevice> _privateDevice;
		Sha256Digest _key;

	public:
		ComputePipelineVariant(std::shared_ptr<PrivateDevice> device, VkPipeline pipeline, const Sha256Digest& key);
		~ComputePipelineVariant();
		ComputePipelineVariant(const ComputePipelineVariant&) = delete;
		ComputePipelineVariant& operator=(const ComputePipelineVariant&) = delete;

		const VkPipeline pipeline;
	};

	class PrivateComputePipelineState: public ComputePipelineState {
	private:
		std::shared_ptr<PrivateDevice> _privateDevice;
		ComputePipelineDescriptor _descriptor;
		bool _requireSimdgroupWidth = false;
		// an empty range when the kernel has no push constants
		VkPushConstantRange _pushConstantRange {};

		// The pipelines made so far, by their specialization constants (which are all a dispatch changes), the most
		// recently used first. Only the most recent ones are kept (see createPipeline()).
		std::mutex _variantsMutex;
		std::list<std::pair<std::vector<uint32_t>, std::shared_ptr<ComputePipelineVariant>>> _variants;
		std::map<std::vector<uint32_t>, decltype(_variants)::iterator> _variantsByKey;

	public:
		PrivateComputePipelineState(std::shared_ptr<PrivateDevice> device, const ComputePipelineDescriptor& descriptor, bool tileFunction = false);
		~PrivateComputePipelineState();

		// Metal sets the number of threads per threadgroup when work is dispatched, while Vulkan has it in the pipeline, as
		// specialization constants of the shader. So a dispatch gets the pipeline made with its threadgroup size, and
		// with the other values it sets as specialization constants:
		//
		// The function's threadgroup memory arguments (FunctionReflection::threadgroupArguments) get the lengths in
		// `threadgroupMemoryLengths`, by index; an argument without one gets a single element.
		//
		// With `gridSize`, the function's grid size constants (FunctionReflection::gridSizeSpecializationIDs) are
		// set to it, so the kernel skips the threads beyond it. The function must have them. A function that reads the
		// stage-in region gets `stageInRegion`.
		//
		// A pipeline is made once for each such set of values and reused by later dispatches with the same values. The
		// caller keeps what it returns for as long as commands it recorded with the pipeline may run.
		std::shared_ptr<ComputePipelineVariant> createPipeline(Size threadsPerThreadgroup, const std::unordered_map<size_t, size_t>& threadgroupMemoryLengths, Size imageblockSize = {}, const std::optional<Size>& gridSize = std::nullopt, const Region& stageInRegion = {});

		/** How many pipelines createPipeline() keeps for later dispatches; the least recently used beyond them are let go. */
		static constexpr size_t maxKeptPipelines = 32;

		/** The number of pipelines kept for later dispatches now (for tests). */
		size_t keptPipelineCount();

		/** Whether the function can be dispatched over a grid that is not a multiple of the threadgroup size. */
		bool supportsPartialThreadgroups() const;

		/** "compute <kernel>", the name pipeline timing reports. */
		std::string timingName() const;

		const FunctionInfo& functionInfo() const;
		VkFormatFeatureFlags2 imageblockStorageFormatRequirements() const;

		virtual std::shared_ptr<Device> device() override;
		virtual size_t imageblockMemoryLength(Size dimensions) override;
		virtual std::shared_ptr<FunctionHandle> functionHandle(std::shared_ptr<Function> function) override;
		virtual std::shared_ptr<ComputePipelineState> newComputePipelineState(const std::vector<std::shared_ptr<Function>>& functions) override;
		virtual std::shared_ptr<VisibleFunctionTable> newVisibleFunctionTable(const VisibleFunctionTableDescriptor& descriptor) override;
		virtual std::shared_ptr<IntersectionFunctionTable> newIntersectionFunctionTable(const IntersectionFunctionTableDescriptor& descriptor) override;

		INDIUM_PROPERTY_REF(DescriptorSetLayouts<1>, d,D,escriptorSetLayouts);
		INDIUM_PROPERTY_READONLY(VkPipelineLayout, l,L,ayout) = VK_NULL_HANDLE;
		// whether the kernel reads textures or samplers from the resource heap, whose set the layout has (see pipelineSetLayouts)
		INDIUM_PROPERTY_READONLY(bool, u,U,sesResourceHeap) = false;
	};
};
