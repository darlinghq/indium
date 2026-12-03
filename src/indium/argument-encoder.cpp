#include <indium/argument-encoder.private.hpp>
#include <indium/buffer.private.hpp>
#include <indium/device.private.hpp>

#include <cstring>
#include <stdexcept>
#include <string>

namespace {
	// Metal writes one 8-byte value (a resource ID or an address) for every id of an argument buffer
	constexpr size_t idSize = sizeof(uint64_t);
};

Indium::ArgumentEncoder::~ArgumentEncoder() {};

void Indium::ArgumentTable::setTexture(size_t id, std::shared_ptr<Texture> texture) {
	std::lock_guard lock(_mutex);
	_textures[id] = std::move(texture);
	++_revision;
};

void Indium::ArgumentTable::setSampler(size_t id, std::shared_ptr<SamplerState> sampler) {
	std::lock_guard lock(_mutex);
	_samplers[id] = std::move(sampler);
	++_revision;
};

void Indium::ArgumentTable::setBuffer(size_t id, std::shared_ptr<Buffer> buffer, size_t offset) {
	std::lock_guard lock(_mutex);
	_buffers[id] = WeakBufferEntry { buffer, offset };
	++_revision;
};

std::shared_ptr<Indium::Texture> Indium::ArgumentTable::texture(size_t id) const {
	std::lock_guard lock(_mutex);
	auto it = _textures.find(id);
	return it == _textures.end() ? nullptr : it->second.lock();
};

std::shared_ptr<Indium::SamplerState> Indium::ArgumentTable::sampler(size_t id) const {
	std::lock_guard lock(_mutex);
	auto it = _samplers.find(id);
	return it == _samplers.end() ? nullptr : it->second.lock();
};

Indium::ArgumentTable::BufferEntry Indium::ArgumentTable::buffer(size_t id) const {
	std::lock_guard lock(_mutex);
	auto it = _buffers.find(id);
	return it == _buffers.end() ? BufferEntry {} : BufferEntry { it->second.buffer.lock(), it->second.offset };
};

void Indium::ArgumentTable::collect(std::vector<std::shared_ptr<Texture>>& textures, std::vector<std::shared_ptr<void>>& others) const {
	std::lock_guard lock(_mutex);
	for (const auto& [id, texture]: _textures) {
		if (auto strong = texture.lock()) {
			textures.push_back(std::move(strong));
		}
	}
	for (const auto& [id, sampler]: _samplers) {
		if (auto strong = sampler.lock()) {
			others.push_back(std::move(strong));
		}
	}
	for (const auto& [id, entry]: _buffers) {
		if (auto strong = entry.buffer.lock()) {
			others.push_back(std::move(strong));
		}
	}
};

void Indium::ArgumentRetention::retain(const std::shared_ptr<ArgumentTable>& table) {
	auto revision = table->revision();
	auto [seen, inserted] = _seen.emplace(table.get(), revision);
	if (!inserted && seen->second == revision) {
		return;
	}
	if (inserted) {
		// so the address the table is keyed by cannot be reused by another one
		_others.push_back(table);
	}
	seen->second = revision;

	// what an earlier draw bound has to stay alive until the command buffer completes, so nothing is dropped when a
	// table changes; what is already held is not added again
	std::vector<std::shared_ptr<Texture>> textures;
	std::vector<std::shared_ptr<void>> others;
	table->collect(textures, others);
	for (auto& texture: textures) {
		if (_held.insert(texture.get()).second) {
			_textures.push_back(std::move(texture));
		}
	}
	for (auto& other: others) {
		if (_held.insert(other.get()).second) {
			_others.push_back(std::move(other));
		}
	}
};

uint64_t Indium::ArgumentTable::revision() const {
	std::lock_guard lock(_mutex);
	return _revision;
};

Indium::PrivateArgumentEncoder::PrivateArgumentEncoder(std::shared_ptr<PrivateDevice> device, ArgumentBufferInfo info):
	_privateDevice(std::move(device)),
	_info(std::move(info))
{
	for (size_t i = 0; i < _info.members.size(); ++i) {
		const auto& member = _info.members[i];
		_memberByFirstId.emplace(member.id, i);
		_encodedLength = std::max(_encodedLength, (member.id + member.arrayLength) * idSize);
	}
};

std::shared_ptr<Indium::Device> Indium::PrivateArgumentEncoder::device() {
	return _privateDevice;
};

size_t Indium::PrivateArgumentEncoder::encodedLength() const {
	return _encodedLength;
};

size_t Indium::PrivateArgumentEncoder::alignment() const {
	return idSize;
};

const Indium::ArgumentBufferMember& Indium::PrivateArgumentEncoder::memberAt(size_t id, ArgumentBufferMemberKind kind) const {
	auto it = _memberByFirstId.upper_bound(id);
	if (it != _memberByFirstId.begin()) {
		const auto& member = _info.members[std::prev(it)->second];
		if (id < member.id + member.arrayLength) {
			if (member.kind != kind) {
				throw std::invalid_argument("member '" + member.name + "' of argument buffer '" + _info.name + "' holds another kind of resource than the one set at id " + std::to_string(id));
			}
			return member;
		}
	}
	throw std::invalid_argument("argument buffer '" + _info.name + "' has no member with id " + std::to_string(id));
};

Indium::ArgumentTable& Indium::PrivateArgumentEncoder::table() const {
	if (!_table) {
		throw std::invalid_argument("argument encoder for '" + _info.name + "' was not given a buffer (setArgumentBuffer)");
	}
	return *_table;
};

void Indium::PrivateArgumentEncoder::setArgumentBuffer(std::shared_ptr<Buffer> buffer, size_t offset) {
	auto privateBuffer = std::dynamic_pointer_cast<PrivateBuffer>(buffer);
	if (!privateBuffer) {
		throw std::invalid_argument("argument buffer '" + _info.name + "' needs a buffer");
	}
	if (offset > privateBuffer->length() || privateBuffer->length() - offset < _encodedLength) {
		throw std::invalid_argument("argument buffer '" + _info.name + "' takes " + std::to_string(_encodedLength) + " bytes, which do not fit in the buffer at offset " + std::to_string(offset));
	}
	_table = privateBuffer->argumentTable(offset);
	_buffer = std::move(privateBuffer);
	_offset = offset;
};

void Indium::PrivateArgumentEncoder::setBuffer(std::shared_ptr<Buffer> buffer, size_t offset, size_t index) {
	memberAt(index, ArgumentBufferMemberKind::Pointer);
	auto& argumentTable = table();

	argumentTable.setBuffer(index, buffer, offset);

	// the address is also where Metal puts it, for an app that reads the argument buffer back
	if (auto memory = static_cast<char*>(_buffer->contents())) {
		uint64_t address = buffer ? buffer->gpuAddress() + offset : 0;
		std::memcpy(memory + _offset + index * idSize, &address, idSize);
		_buffer->didModifyRange({ _offset + index * idSize, idSize });
	}
};

void Indium::PrivateArgumentEncoder::setBuffers(const std::vector<std::shared_ptr<Buffer>>& buffers, const std::vector<size_t>& offsets, Range<size_t> range) {
	if (buffers.size() < range.length || offsets.size() < range.length) {
		throw std::invalid_argument("setBuffers needs a buffer and an offset for each of the " + std::to_string(range.length) + " ids");
	}
	for (size_t i = 0; i < range.length; ++i) {
		setBuffer(buffers[i], offsets[i], range.start + i);
	}
};

void Indium::PrivateArgumentEncoder::setTexture(std::shared_ptr<Texture> texture, size_t index) {
	memberAt(index, ArgumentBufferMemberKind::Texture);
	table().setTexture(index, std::move(texture));
};

void Indium::PrivateArgumentEncoder::setTextures(const std::vector<std::shared_ptr<Texture>>& textures, Range<size_t> range) {
	if (textures.size() < range.length) {
		throw std::invalid_argument("setTextures needs a texture for each of the " + std::to_string(range.length) + " ids");
	}
	for (size_t i = 0; i < range.length; ++i) {
		setTexture(textures[i], range.start + i);
	}
};

void Indium::PrivateArgumentEncoder::setSamplerState(std::shared_ptr<SamplerState> state, size_t index) {
	memberAt(index, ArgumentBufferMemberKind::Sampler);
	table().setSampler(index, std::move(state));
};

void Indium::PrivateArgumentEncoder::setSamplerStates(const std::vector<std::shared_ptr<SamplerState>>& states, Range<size_t> range) {
	if (states.size() < range.length) {
		throw std::invalid_argument("setSamplerStates needs a sampler state for each of the " + std::to_string(range.length) + " ids");
	}
	for (size_t i = 0; i < range.length; ++i) {
		setSamplerState(states[i], range.start + i);
	}
};
