// Copyright (C) 2026 Lubos Dolezel
// SPDX-License-Identifier: MPL-2.0

#include <indium/command-timestamps.private.hpp>
#include <indium/device.private.hpp>
#include <indium/dynamic-vk.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <ctime>
#include <limits>

Indium::CommandTimestampPool::CommandTimestampPool(PrivateDevice& device):
	_device(device)
{
	if (_device.timestampValidBits() == 0) {
		return;
	}
	VkQueryPoolCreateInfo info {};
	info.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
	info.queryType = VK_QUERY_TYPE_TIMESTAMP;
	info.queryCount = queryCount;
	if (DynamicVK::vkCreateQueryPool(_device.device(), &info, nullptr, &_pool) != VK_SUCCESS) {
		_pool = VK_NULL_HANDLE;
		return;
	}

	// a value and its availability per query
	VkBufferCreateInfo bufferInfo {};
	bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	bufferInfo.size = queryCount * 2 * sizeof(uint64_t);
	bufferInfo.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
	bool usable = DynamicVK::vkCreateBuffer(_device.device(), &bufferInfo, nullptr, &_results) == VK_SUCCESS;
	if (usable) {
		VkMemoryRequirements requirements;
		DynamicVK::vkGetBufferMemoryRequirements(_device.device(), _results, &requirements);
		VkMemoryAllocateInfo allocateInfo {};
		allocateInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
		allocateInfo.allocationSize = requirements.size;
		allocateInfo.memoryTypeIndex = _device.findMemoryType(requirements.memoryTypeBits, StorageMode::Shared, CPUCacheMode::DefaultCache);
		void* mapped = nullptr;
		usable = DynamicVK::vkAllocateMemory(_device.device(), &allocateInfo, nullptr, &_resultsMemory) == VK_SUCCESS &&
			DynamicVK::vkBindBufferMemory(_device.device(), _results, _resultsMemory, 0) == VK_SUCCESS &&
			DynamicVK::vkMapMemory(_device.device(), _resultsMemory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS;
		_mapped = static_cast<uint64_t*>(mapped);
	}
	if (!usable) {
		// no times: command buffers run without timestamps
		return;
	}
	_freePairs.reserve(queryCount / 2);
	for (uint32_t query = 0; query < queryCount; query += 2) {
		_freePairs.push_back(query);
	}
}

Indium::CommandTimestampPool::~CommandTimestampPool()
{
	if (_results != VK_NULL_HANDLE) {
		DynamicVK::vkDestroyBuffer(_device.device(), _results, nullptr);
	}
	if (_resultsMemory != VK_NULL_HANDLE) {
		DynamicVK::vkFreeMemory(_device.device(), _resultsMemory, nullptr);
	}
	if (_pool != VK_NULL_HANDLE) {
		DynamicVK::vkDestroyQueryPool(_device.device(), _pool, nullptr);
	}
}

std::shared_ptr<Indium::CommandTimestamps> Indium::CommandTimestampPool::acquire()
{
	std::lock_guard<std::mutex> lock(_mutex);
	if (_pool == VK_NULL_HANDLE || _freePairs.empty()) {
		return nullptr;
	}
	uint32_t first = _freePairs.back();
	_freePairs.pop_back();
	// not available until this use of the pair has run
	std::memset(_mapped + first * 2, 0, 4 * sizeof(uint64_t));
	return std::shared_ptr<CommandTimestamps>(new CommandTimestamps(*this, first));
}

void Indium::CommandTimestampPool::release(uint32_t firstQuery)
{
	std::lock_guard<std::mutex> lock(_mutex);
	_freePairs.push_back(firstQuery);
}

Indium::CommandTimestamps::CommandTimestamps(CommandTimestampPool& owner, uint32_t firstQuery):
	_owner(&owner),
	_firstQuery(firstQuery)
{
}

Indium::CommandTimestamps::~CommandTimestamps()
{
	if (_owner != nullptr) {
		_owner->release(_firstQuery);
	}
}

void Indium::CommandTimestamps::recordStart(VkCommandBuffer commandBuffer)
{
	DynamicVK::vkCmdResetQueryPool(commandBuffer, _owner->pool(), _firstQuery, 2);
	DynamicVK::vkCmdWriteTimestamp(commandBuffer, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, _owner->pool(), _firstQuery);
}

void Indium::CommandTimestamps::recordEnd(VkCommandBuffer commandBuffer)
{
	DynamicVK::vkCmdWriteTimestamp(commandBuffer, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, _owner->pool(), _firstQuery + 1);
	DynamicVK::vkCmdCopyQueryPoolResults(commandBuffer, _owner->pool(), _firstQuery, 2, _owner->_results,
		_firstQuery * 2 * sizeof(uint64_t), 2 * sizeof(uint64_t),
		VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT | VK_QUERY_RESULT_WAIT_BIT);
	VkMemoryBarrier barrier {};
	barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
	DynamicVK::vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &barrier,
		0, nullptr, 0, nullptr);
}

void Indium::CommandTimestamps::resolve()
{
	if (_owner == nullptr) {
		return;
	}
	auto& device = _owner->device();
	timespec completion {};
	clock_gettime(CLOCK_MONOTONIC, &completion);
	const uint64_t completed = static_cast<uint64_t>(completion.tv_sec) * 1000000000ull + completion.tv_nsec;

	VkMappedMemoryRange range {};
	range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
	range.memory = _owner->_resultsMemory;
	range.size = VK_WHOLE_SIZE;
	VkResult result = DynamicVK::vkInvalidateMappedMemoryRanges(device.device(), 1, &range);
	uint64_t data[4];
	std::memcpy(data, _owner->_mapped + _firstQuery * 2, sizeof(data));
	_owner->release(_firstQuery);
	_owner = nullptr;
	if (result != VK_SUCCESS || data[1] == 0 || data[3] == 0) {
		return;
	}

	const uint32_t validBits = device.timestampValidBits();
	const uint64_t mask = validBits >= 64 ? std::numeric_limits<uint64_t>::max() : ((uint64_t { 1 } << validBits) - 1);
	const uint64_t durationTicks = (data[2] - data[0]) & mask;
	const double period = device.timestampPeriod();

	uint64_t sampledHost = 0;
	uint64_t sampledTicks = 0;
	double endHost = static_cast<double>(completed);
	if (device.sampleCalibratedTimestamps(sampledHost, sampledTicks)) {
		const uint64_t delta = (data[2] - sampledTicks) & mask;
		const double signedDelta = delta > mask / 2
			? -static_cast<double>((sampledTicks - data[2]) & mask)
			: static_cast<double>(delta);
		endHost = std::min(endHost, static_cast<double>(sampledHost) + signedDelta * period);
	}
	// Without calibration, keep the GPU duration and anchor it at the observed completion.
	const double startHost = endHost - static_cast<double>(durationTicks) * period;
	if (!std::isfinite(startHost) || !std::isfinite(endHost) || startHost < 0 || endHost < startHost ||
	    endHost >= std::ldexp(1.0, 64)) {
		return;
	}

	{
		std::lock_guard<std::mutex> lock(_mutex);
		_startNanoseconds = static_cast<uint64_t>(startHost);
		_endNanoseconds = static_cast<uint64_t>(endHost);
		_resolved = true;
	}
}

bool Indium::CommandTimestamps::timeRange(uint64_t* startNanoseconds, uint64_t* endNanoseconds) const
{
	std::lock_guard<std::mutex> lock(_mutex);
	if (!_resolved) {
		return false;
	}
	if (startNanoseconds) {
		*startNanoseconds = _startNanoseconds;
	}
	if (endNanoseconds) {
		*endNanoseconds = _endNanoseconds;
	}
	return true;
}
