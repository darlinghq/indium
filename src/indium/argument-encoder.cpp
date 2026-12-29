#include <indium/argument-encoder.private.hpp>
#include <indium/buffer.private.hpp>
#include <indium/device.private.hpp>
#include <indium/sampler.private.hpp>
#include <indium/texture.private.hpp>

#include <algorithm>
#include <cstring>
#include <map>
#include <stdexcept>
#include <string>

namespace {
	// Metal writes one 8-byte value (a resource ID or an address) for every id of an argument buffer
	constexpr size_t idSize = sizeof(uint64_t);

	/**
	 * What the values an app may write into an argument buffer name. Entries are weak, and one that expired is
	 * dropped when the maps grow.
	 */
	/**
	 * A texture's or sampler's resource ID holds its element of the device's resource heap (see
	 * Indium::ResourceHeap) in its low 32 bits, which a function that reads it from an argument buffer indexes the
	 * heap with; bit 48 is set in every ID and bit 40 in a sampler's, so that IDs are far from zero and no texture
	 * has a sampler's. A resource the heap cannot take gets an ID from bit 49 on, which names no element.
	 */
	constexpr uint64_t heapIDBase = uint64_t(1) << 48;
	constexpr uint64_t samplerIDBit = uint64_t(1) << 40;

	/**
	 * What the values an app may write into an argument buffer name. Entries are weak, and one that expired is
	 * dropped when the maps grow; its element of the heap is freed then.
	 */
	struct Resources {
		std::mutex mutex;
		// the IDs of resources the heap cannot take
		uint64_t lastID = uint64_t(1) << 49;
		struct Entry {
			uint64_t id = 0;
			std::weak_ptr<void> object;
			// the device whose heap holds the resource, and its element there (0 for none)
			std::weak_ptr<Indium::PrivateDevice> device;
			uint32_t element = 0;
			bool sampler = false;
		};
		// the object's address to its ID; the weak pointer tells a new object at a reused address from the old one
		std::map<const void*, Entry> ids;
		std::map<uint64_t, std::weak_ptr<Indium::Texture>> textures;
		std::map<uint64_t, std::weak_ptr<Indium::SamplerState>> samplers;
		struct Range {
			size_t length;
			std::weak_ptr<Indium::PrivateBuffer> buffer;
		};
		std::map<uint64_t, Range> buffers;
		size_t purgeAt = 64;

		// forgets the resource of `entry`, which is gone, and frees its element of the heap
		void forget(const Entry& entry) {
			textures.erase(entry.id);
			samplers.erase(entry.id);
			if (entry.element == 0) {
				return;
			}
			if (auto device = entry.device.lock()) {
				if (entry.sampler) {
					device->resourceHeap().removeSampler(entry.element);
				} else {
					device->resourceHeap().removeTexture(entry.element);
				}
			}
		}

		void purge() {
			if (ids.size() + buffers.size() < purgeAt) {
				return;
			}
			for (auto it = ids.begin(); it != ids.end();) {
				if (it->second.object.expired()) {
					forget(it->second);
					it = ids.erase(it);
				} else {
					++it;
				}
			}
			for (auto it = buffers.begin(); it != buffers.end();) {
				it = it->second.buffer.expired() ? buffers.erase(it) : std::next(it);
			}
			purgeAt = std::max<size_t>(64, 2 * (ids.size() + buffers.size()));
		}
	};

	Resources& resources() {
		// not destroyed: resources may be released while the process exits
		static Resources* instance = new Resources;
		return *instance;
	}

	// `addToHeap` puts the object into the heap of `device` and returns its element there, or 0
	template<typename T, typename AddToHeap>
	uint64_t resourceID(const std::shared_ptr<T>& object, std::map<uint64_t, std::weak_ptr<T>> Resources::* byID, bool sampler, std::shared_ptr<Indium::PrivateDevice> device, AddToHeap&& addToHeap) {
		if (!object) {
			return 0;
		}
		auto& all = resources();
		std::lock_guard lock(all.mutex);
		auto it = all.ids.find(object.get());
		if (it != all.ids.end()) {
			if (!it->second.object.expired()) {
				return it->second.id;
			}
			// an object that is gone had this address
			all.forget(it->second);
			all.ids.erase(it);
		}
		all.purge();
		Resources::Entry entry;
		entry.object = object;
		entry.sampler = sampler;
		entry.element = device ? addToHeap(device->resourceHeap()) : 0;
		if (entry.element != 0) {
			entry.device = device;
			entry.id = heapIDBase | (sampler ? samplerIDBit : 0) | entry.element;
		} else {
			entry.id = ++all.lastID;
		}
		all.ids[object.get()] = entry;
		(all.*byID)[entry.id] = object;
		return entry.id;
	}

	template<typename T>
	std::shared_ptr<T> resourceOf(uint64_t id, std::map<uint64_t, std::weak_ptr<T>> Resources::* byID) {
		auto& all = resources();
		std::lock_guard lock(all.mutex);
		auto it = (all.*byID).find(id);
		if (it == (all.*byID).end()) {
			return nullptr;
		}
		if (auto object = it->second.lock()) {
			return object;
		}
		for (auto entry = all.ids.begin(); entry != all.ids.end(); ++entry) {
			if (entry->second.id == id) {
				all.forget(entry->second);
				all.ids.erase(entry);
				break;
			}
		}
		return nullptr;
	}

	Indium::ArgumentTable::BufferEntry bufferAt(uint64_t address) {
		auto& all = resources();
		std::lock_guard lock(all.mutex);
		auto it = all.buffers.upper_bound(address);
		if (it == all.buffers.begin()) {
			return {};
		}
		--it;
		if (address - it->first >= it->second.length) {
			return {};
		}
		auto buffer = it->second.buffer.lock();
		if (!buffer) {
			return {};
		}
		return { std::move(buffer), static_cast<size_t>(address - it->first) };
	}
};

uint64_t Indium::textureResourceID(const std::shared_ptr<Texture>& texture) {
	auto privateTexture = std::dynamic_pointer_cast<PrivateTexture>(texture);
	auto device = privateTexture ? std::dynamic_pointer_cast<PrivateDevice>(privateTexture->device()) : nullptr;
	return resourceID(texture, &Resources::textures, false, device, [&](ResourceHeap& heap) {
		return heap.addTexture(*privateTexture);
	});
};

uint64_t Indium::samplerResourceID(const std::shared_ptr<SamplerState>& sampler) {
	auto privateSampler = std::dynamic_pointer_cast<PrivateSamplerState>(sampler);
	auto device = privateSampler ? std::dynamic_pointer_cast<PrivateDevice>(privateSampler->device()) : nullptr;
	return resourceID(sampler, &Resources::samplers, true, device, [&](ResourceHeap& heap) {
		return heap.addSampler(*privateSampler);
	});
};

void Indium::registerBufferAddress(const std::shared_ptr<PrivateBuffer>& buffer, uint64_t address, size_t length) {
	if (!buffer || !address) {
		return;
	}
	auto& all = resources();
	std::lock_guard lock(all.mutex);
	all.purge();
	all.buffers[address] = Resources::Range { length, buffer };
};

std::shared_ptr<Indium::ArgumentTable> Indium::syncedArgumentTable(PrivateBuffer& buffer, size_t offset, const ArgumentBufferInfo& info) {
	auto table = buffer.existingArgumentTable(offset);
	auto memory = static_cast<const char*>(buffer.contents());
	if (!memory || offset > buffer.length() || buffer.length() - offset < info.encodedLength) {
		return table;
	}
	for (const auto& member: info.members) {
		if (member.kind == ArgumentBufferMemberKind::Data) {
			continue;
		}
		for (size_t element = 0; element < member.arrayLength; ++element) {
			uint64_t value = 0;
			std::memcpy(&value, memory + offset + member.offset + element * idSize, idSize);
			if (!table) {
				if (!value) {
					continue;
				}
				table = buffer.argumentTable(offset);
			}
			table->sync(member.id + element, member.kind, value);
		}
	}
	return table;
};

Indium::ArgumentEncoder::~ArgumentEncoder() {};

void Indium::ArgumentTable::setTexture(size_t id, std::shared_ptr<Texture> texture, uint64_t written) {
	std::lock_guard lock(_mutex);
	_textures[id] = std::move(texture);
	_written[id] = written;
	++_revision;
};

void Indium::ArgumentTable::setSampler(size_t id, std::shared_ptr<SamplerState> sampler, uint64_t written) {
	std::lock_guard lock(_mutex);
	_samplers[id] = std::move(sampler);
	_written[id] = written;
	++_revision;
};

void Indium::ArgumentTable::setBuffer(size_t id, std::shared_ptr<Buffer> buffer, size_t offset, uint64_t written) {
	std::lock_guard lock(_mutex);
	_buffers[id] = WeakBufferEntry { buffer, offset };
	_written[id] = written;
	++_revision;
};

void Indium::ArgumentTable::sync(size_t id, ArgumentBufferMemberKind kind, uint64_t value) {
	{
		std::lock_guard lock(_mutex);
		auto it = _written.find(id);
		if (value == (it == _written.end() ? 0 : it->second)) {
			return;
		}
	}
	switch (kind) {
		case ArgumentBufferMemberKind::Texture:
			setTexture(id, resourceOf(value, &Resources::textures), value);
			break;
		case ArgumentBufferMemberKind::Sampler:
			setSampler(id, resourceOf(value, &Resources::samplers), value);
			break;
		case ArgumentBufferMemberKind::Pointer: {
			auto entry = bufferAt(value);
			setBuffer(id, entry.buffer, entry.offset, value);
			break;
		}
		case ArgumentBufferMemberKind::Data:
			break;
	}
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
		_memberByFirstId.emplace(_info.members[i].id, i);
	}
};

Indium::PrivateArgumentEncoder::PrivateArgumentEncoder(std::shared_ptr<PrivateDevice> device, const ArgumentMemberInfo& type):
	_privateDevice(std::move(device)),
	_requiresMappedMemory(true)
{
	using Kind = ArgumentMemberInfo::Kind;
	_info.name = type.name.empty() ? type.typeName : type.name;
	_info.encodedLength = type.size;
	_info.alignment = type.alignment;
	if (type.kind != Kind::Struct || !type.size || !type.alignment) {
		throw std::invalid_argument("the argument buffer has no reflected structure layout");
	}

	// AIR reads these slots through the buffer address. The offsets describe the original layout.
	auto addMembers = [&](auto& recurse, const ArgumentMemberInfo& member, size_t byteBase, size_t indexBase) -> void {
		if (member.offset > type.size - byteBase || member.argumentIndex > SIZE_MAX - indexBase) {
			throw std::invalid_argument("an argument buffer member lies outside its reflected layout");
		}
		const size_t offset = byteBase + member.offset;
		const size_t index = indexBase + member.argumentIndex;
		if (member.kind == Kind::Struct) {
			for (const auto& child: member.children) recurse(recurse, child, offset, index);
			return;
		}
		if (member.kind == Kind::Value) return;

		const ArgumentMemberInfo* slot = &member;
		size_t count = 1;
		if (slot->kind == Kind::Array && slot->children.size() == 1
			&& slot->stride == idSize && slot->argumentIndexStride == 1) {
			count = slot->arrayLength;
			slot = &slot->children.front();
		}
		ArgumentBufferMember item;
		switch (slot->kind) {
			case Kind::Pointer: item.kind = ArgumentBufferMemberKind::Pointer; break;
			case Kind::Texture: item.kind = ArgumentBufferMemberKind::Texture; break;
			case Kind::Sampler: item.kind = ArgumentBufferMemberKind::Sampler; break;
			default: throw std::invalid_argument("the argument buffer uses an unsupported array layout");
		}
		if (count == 0 || count > (type.size - offset) / idSize || count > SIZE_MAX - index) {
			throw std::invalid_argument("argument buffer resource slots lie outside their reflected layout");
		}
		const auto next = _memberByFirstId.lower_bound(index);
		if ((next != _memberByFirstId.end() && next->first - index < count)
			|| (next != _memberByFirstId.begin() && index - std::prev(next)->first
				< _info.members[std::prev(next)->second].arrayLength)) {
			throw std::invalid_argument("argument buffer members use overlapping indices");
		}
		item.name = member.name;
		item.id = index;
		item.offset = offset;
		item.arrayLength = count;
		_memberByFirstId.emplace(index, _info.members.size());
		_info.members.push_back(std::move(item));
		if (slot->argumentBuffer && slot->kind == Kind::Pointer && slot->children.size() == 1) {
			_nestedBuffers.emplace(index, slot->children.front());
		}
	};
	for (const auto& member: type.children) addMembers(addMembers, member, 0, 0);
};

std::shared_ptr<Indium::Device> Indium::PrivateArgumentEncoder::device() {
	return _privateDevice;
};

size_t Indium::PrivateArgumentEncoder::encodedLength() const {
	return _info.encodedLength;
};

size_t Indium::PrivateArgumentEncoder::alignment() const {
	return _info.alignment;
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
	if (!privateBuffer || privateBuffer->device() != _privateDevice) {
		throw std::invalid_argument("argument buffer '" + _info.name + "' needs a buffer of this device");
	}
	if (offset > privateBuffer->length() || privateBuffer->length() - offset < _info.encodedLength) {
		throw std::invalid_argument("argument buffer '" + _info.name + "' takes " + std::to_string(_info.encodedLength) + " bytes, which do not fit in the buffer at offset " + std::to_string(offset));
	}
	if (_requiresMappedMemory && (!privateBuffer->contents() || offset % _info.alignment != 0)) {
		throw std::invalid_argument("the argument buffer needs aligned CPU-accessible storage");
	}
	_table = privateBuffer->argumentTable(offset);
	_buffer = std::move(privateBuffer);
	_offset = offset;
};

void* Indium::PrivateArgumentEncoder::constantData(size_t index) {
	const auto& member = memberAt(index, ArgumentBufferMemberKind::Data);
	table();
	auto memory = static_cast<char*>(_buffer->contents());
	if (!memory) {
		throw std::invalid_argument("constant data of argument buffer '" + _info.name + "' needs a mapped buffer");
	}
	return memory + _offset + member.offset + (index - member.id) * member.byteSize;
};

std::shared_ptr<Indium::ArgumentEncoder> Indium::PrivateArgumentEncoder::newArgumentEncoder(size_t index) {
	const ArgumentBufferMember* member = nullptr;
	try {
		member = &memberAt(index, ArgumentBufferMemberKind::Pointer);
	} catch (const std::invalid_argument&) {
		return nullptr;
	}
	if (member->nestedArgumentBuffer) {
		return std::make_shared<PrivateArgumentEncoder>(_privateDevice, *member->nestedArgumentBuffer);
	}
	const auto nested = _nestedBuffers.find(member->id);
	return nested == _nestedBuffers.end() ? nullptr : std::make_shared<PrivateArgumentEncoder>(_privateDevice, nested->second);
};

void Indium::PrivateArgumentEncoder::writeSlot(const ArgumentBufferMember& member, size_t index, uint64_t value) {
	if (auto memory = static_cast<char*>(_buffer->contents())) {
		const size_t at = _offset + member.offset + (index - member.id) * idSize;
		std::memcpy(memory + at, &value, idSize);
		_buffer->didModifyRange({ at, idSize });
	}
};

void Indium::PrivateArgumentEncoder::setBuffer(std::shared_ptr<Buffer> buffer, size_t offset, size_t index) {
	const auto& member = memberAt(index, ArgumentBufferMemberKind::Pointer);
	auto& argumentTable = table();
	if (buffer && buffer->device() != _privateDevice) {
		throw std::invalid_argument("the encoded buffer does not belong to this device");
	}

	// the address is also where Metal puts it, for an app that reads or copies the argument buffer
	const uint64_t address = buffer ? buffer->gpuAddress() + offset : 0;
	argumentTable.setBuffer(index, std::move(buffer), offset, address);
	writeSlot(member, index, address);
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
	const auto& member = memberAt(index, ArgumentBufferMemberKind::Texture);
	if (texture && texture->device() != _privateDevice) {
		throw std::invalid_argument("the encoded texture does not belong to this device");
	}
	const uint64_t id = textureResourceID(texture);
	table().setTexture(index, std::move(texture), id);
	writeSlot(member, index, id);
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
	const auto& member = memberAt(index, ArgumentBufferMemberKind::Sampler);
	if (state && state->device() != _privateDevice) {
		throw std::invalid_argument("the encoded sampler does not belong to this device");
	}
	const uint64_t id = samplerResourceID(state);
	table().setSampler(index, std::move(state), id);
	writeSlot(member, index, id);
};

void Indium::PrivateArgumentEncoder::setSamplerStates(const std::vector<std::shared_ptr<SamplerState>>& states, Range<size_t> range) {
	if (states.size() < range.length) {
		throw std::invalid_argument("setSamplerStates needs a sampler state for each of the " + std::to_string(range.length) + " ids");
	}
	for (size_t i = 0; i < range.length; ++i) {
		setSamplerState(states[i], range.start + i);
	}
};
