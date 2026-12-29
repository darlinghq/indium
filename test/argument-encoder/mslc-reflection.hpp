// Reads the reflection JSON of mslc (reflection_version 2) into an Indium::LibraryReflection.
//
// Indium takes values, not a wire format, so this is what the layer that embeds it (darling-metal, in Objective-C)
// does. It is a test helper, not part of the library, and it stops on anything it does not know instead of guessing.

#pragma once

#include <indium/indium.hpp>

#include <cctype>
#include <cstdlib>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace MslcReflection {

struct Json {
	enum class Type { Null, Bool, Number, String, Array, Object };
	Type type = Type::Null;
	bool boolean = false;
	double number = 0;
	std::string string;
	std::vector<Json> array;
	std::vector<std::pair<std::string, Json>> object;

	const Json* find(const std::string& key) const {
		for (const auto& [name, value]: object) {
			if (name == key) {
				return &value;
			}
		}
		return nullptr;
	}

	const Json& at(const std::string& key) const {
		auto found = find(key);
		if (!found) {
			throw std::runtime_error("reflection has no '" + key + "'");
		}
		return *found;
	}

	size_t size_t_() const {
		if (type != Type::Number || number < 0) {
			throw std::runtime_error("expected a non-negative number");
		}
		return static_cast<size_t>(number);
	}

	const std::string& str() const {
		if (type != Type::String) {
			throw std::runtime_error("expected a string");
		}
		return string;
	}
};

class Parser {
public:
	explicit Parser(const std::string& text): _text(text) {}

	Json parse() {
		auto value = parseValue();
		skip();
		if (_at != _text.size()) {
			throw std::runtime_error("trailing text after the JSON document");
		}
		return value;
	}

private:
	void skip() {
		while (_at < _text.size() && std::isspace(static_cast<unsigned char>(_text[_at]))) {
			++_at;
		}
	}

	void expect(char c) {
		skip();
		if (_at >= _text.size() || _text[_at] != c) {
			throw std::runtime_error(std::string("expected '") + c + "'");
		}
		++_at;
	}

	std::string parseString() {
		expect('"');
		std::string result;
		while (_at < _text.size() && _text[_at] != '"') {
			if (_text[_at] == '\\') {
				++_at;
				if (_at >= _text.size()) {
					break;
				}
				char escaped = _text[_at];
				if (escaped != '"' && escaped != '\\' && escaped != '/') {
					throw std::runtime_error("an escape this reader does not know");
				}
			}
			result += _text[_at++];
		}
		expect('"');
		return result;
	}

	Json parseValue() {
		skip();
		if (_at >= _text.size()) {
			throw std::runtime_error("unexpected end of the JSON document");
		}
		Json value;
		char c = _text[_at];
		if (c == '{') {
			value.type = Json::Type::Object;
			++_at;
			skip();
			if (_text[_at] == '}') {
				++_at;
				return value;
			}
			while (true) {
				skip();
				auto key = parseString();
				expect(':');
				value.object.emplace_back(std::move(key), parseValue());
				skip();
				if (_text[_at] == ',') {
					++_at;
					continue;
				}
				expect('}');
				return value;
			}
		} else if (c == '[') {
			value.type = Json::Type::Array;
			++_at;
			skip();
			if (_text[_at] == ']') {
				++_at;
				return value;
			}
			while (true) {
				value.array.push_back(parseValue());
				skip();
				if (_text[_at] == ',') {
					++_at;
					continue;
				}
				expect(']');
				return value;
			}
		} else if (c == '"') {
			value.type = Json::Type::String;
			value.string = parseString();
			return value;
		} else if (_text.compare(_at, 4, "true") == 0 || _text.compare(_at, 5, "false") == 0) {
			value.type = Json::Type::Bool;
			value.boolean = _text[_at] == 't';
			_at += value.boolean ? 4 : 5;
			return value;
		} else if (_text.compare(_at, 4, "null") == 0) {
			_at += 4;
			return value;
		}
		char* end = nullptr;
		value.type = Json::Type::Number;
		value.number = std::strtod(_text.c_str() + _at, &end);
		if (end == _text.c_str() + _at) {
			throw std::runtime_error("not a JSON value");
		}
		_at = end - _text.c_str();
		return value;
	}

	const std::string& _text;
	size_t _at = 0;
};

inline Indium::TextureAccessType textureAccess(const std::string& access) {
	if (access == "Sample") return Indium::TextureAccessType::Sample;
	if (access == "Read") return Indium::TextureAccessType::Read;
	if (access == "Write") return Indium::TextureAccessType::Write;
	if (access == "ReadWrite") return Indium::TextureAccessType::ReadWrite;
	throw std::runtime_error("unknown texture access '" + access + "'");
}

inline Indium::ArgumentBufferInfo readArgumentBuffer(const Json& json);

inline Indium::ArgumentBufferMember readMember(const Json& json) {
	Indium::ArgumentBufferMember member;
	member.name = json.at("name").str();
	member.id = json.at("id").size_t_();
	member.arrayLength = json.at("array_length").size_t_();
	member.offset = json.at("offset").size_t_();
	const size_t size = json.at("size").size_t_();
	if (member.arrayLength == 0 || size % member.arrayLength != 0) {
		throw std::runtime_error("a member whose size does not match its array length");
	}
	member.byteSize = size / member.arrayLength;

	const auto& kind = json.at("kind").str();
	if (kind == "Data") {
		member.kind = Indium::ArgumentBufferMemberKind::Data;
		return member;
	}
	if (const auto* descriptor = json.find("descriptor")) {
		member.internalIndex = descriptor->at("binding").size_t_();
	}
	if (kind == "Texture") {
		member.kind = Indium::ArgumentBufferMemberKind::Texture;
		member.textureAccessType = textureAccess(json.at("texture_access").str());
		// descriptor_type decides what is bound, not texture_access: a read-only texture or texture_buffer is a sampled
		// image or a uniform texel buffer, which indium binds for the access Sample (read by sampling) or Fetch (read by
		// coordinate)
		const auto* descriptor = json.find("descriptor_type");
		const std::string descriptorType = descriptor ? descriptor->str() : std::string();
		if (descriptorType.empty()) {
			// Nested encoder metadata has no Vulkan descriptor of its own.
		} else if (descriptorType == "SampledImage" || descriptorType == "UniformTexelBuffer") {
			if (member.textureAccessType != Indium::TextureAccessType::Sample) {
				member.textureAccessType = Indium::TextureAccessType::Fetch;
			}
		} else if (descriptorType == "StorageImage" || descriptorType == "StorageTexelBuffer") {
			if (member.textureAccessType == Indium::TextureAccessType::Sample) {
				throw std::runtime_error("a storage descriptor with the access Sample");
			}
		} else {
			throw std::runtime_error("unknown descriptor type '" + descriptorType + "'");
		}
		member.texelBuffer = descriptorType == "UniformTexelBuffer" || descriptorType == "StorageTexelBuffer";
	} else if (kind == "Sampler") {
		member.kind = Indium::ArgumentBufferMemberKind::Sampler;
	} else if (kind == "Pointer") {
		member.kind = Indium::ArgumentBufferMemberKind::Pointer;
		if (const auto* blockMember = json.find("member")) {
			member.addressBlockMember = blockMember->size_t_();
		}
		member.writable = json.at("access").str() == "ReadWrite";
		if (const auto* nested = json.find("nested")) {
			member.nestedArgumentBuffer = std::make_shared<Indium::ArgumentBufferInfo>(readArgumentBuffer(*nested));
		}
	} else {
		throw std::runtime_error("unknown argument buffer member kind '" + kind + "'");
	}
	return member;
}

inline Indium::ArgumentBufferInfo readArgumentBuffer(const Json& json) {
	Indium::ArgumentBufferInfo info;
	info.encodedLength = json.at("encoded_length").size_t_();
	info.alignment = json.at("alignment").size_t_();
	for (const auto& member: json.at("members").array) {
		info.members.push_back(readMember(member));
	}
	return info;
}

inline Indium::FunctionType functionType(const std::string& stage) {
	if (stage == "compute" || stage == "kernel") return Indium::FunctionType::Kernel;
	if (stage == "vertex") return Indium::FunctionType::Vertex;
	if (stage == "fragment") return Indium::FunctionType::Fragment;
	throw std::runtime_error("unknown stage '" + stage + "'");
}

/** Throws std::runtime_error with the reason when the document is not one this reader understands. */
inline Indium::LibraryReflection read(const std::string& document) {
	Json root = Parser(document).parse();
	if (root.at("reflection_version").size_t_() != 2) {
		throw std::runtime_error("not reflection_version 2");
	}

	Indium::LibraryReflection reflection;
	for (const auto& entry: root.at("entry_points").array) {
		Indium::FunctionReflection function;
		function.functionType = functionType(entry.at("stage").str());

		for (const auto& binding: entry.at("bindings").array) {
			const auto& kind = binding.at("kind").str();
			if (kind == "ArgumentBuffer") {
				Indium::ArgumentBufferInfo info = readArgumentBuffer(binding);
				info.index = binding.at("metal_index").size_t_();
				info.name = binding.at("name").str();
				if (const auto* requirements = binding.find("requires")) {
					for (const auto& requirement: requirements->array) {
						info.readsMemory = info.readsMemory || requirement.str() == "buffer_memory";
						function.usesResourceHeap = function.usesResourceHeap || requirement.str() == "resource_heap";
					}
				}
				function.argumentBuffers.push_back(std::move(info));
			} else if (kind == "Buffer") {
				Indium::BindingDescriptor descriptor;
				descriptor.type = Indium::BindingType::Buffer;
				descriptor.index = binding.at("metal_index").size_t_();
				descriptor.internalIndex = binding.at("descriptor").at("binding").size_t_();
				descriptor.addressBlockMember = binding.at("member").size_t_();
				function.bindings.push_back(descriptor);
			} else if (kind == "StageInput" || kind == "StageOutput") {
				// These do not affect argument-buffer reflection.
			} else {
				throw std::runtime_error("binding kind '" + kind + "' is not read by this helper");
			}
		}
		reflection.functions.emplace(entry.at("name").str(), std::move(function));
	}
	return reflection;
}

}
