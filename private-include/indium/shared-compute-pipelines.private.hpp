// Copyright (C) 2026 Lubos Dolezel
#pragma once

#include <indium/sha256.private.hpp>

#include <map>
#include <memory>
#include <mutex>

namespace Indium {
	class ComputePipelineVariant;

	/**
	 * The Vulkan compute pipelines of a device that are in use, by a hash of all that they are made from. An
	 * application may make many pipeline states from the same code, and one process can serve several applications (as
	 * the render host of the iOS Simulator does). A driver may keep megabytes for each pipeline, so pipeline states
	 * share the ones that would be equal. The references are weak: a pipeline is destroyed with its last user.
	 */
	class SharedComputePipelines {
	public:
		std::shared_ptr<ComputePipelineVariant> find(const Sha256Digest& key);

		/** Adds a new pipeline and returns it, or the one that another thread has added since. */
		std::shared_ptr<ComputePipelineVariant> insert(const Sha256Digest& key, std::shared_ptr<ComputePipelineVariant> pipeline);

		/** Called when the pipeline with this key is destroyed. */
		void forget(const Sha256Digest& key);

		/** The number of pipelines in use (for tests). */
		size_t count();

	private:
		std::mutex _mutex;
		std::map<Sha256Digest, std::weak_ptr<ComputePipelineVariant>> _pipelines;
	};
};
