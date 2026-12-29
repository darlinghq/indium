// Copyright (C) 2026 Lubos Dolezel
#pragma once

constexpr char heap_residency_reflection[] = R"JSON(
{
	"reflection_version": 2,
	"entry_points": [
		{
			"name": "readTarget",
			"stage": "compute",
			"local_size": [1, 1, 1],
			"bindings": [
				{ "kind": "Buffer", "metal_index": 0, "descriptor": { "set": 0, "binding": 0 }, "member": 0, "param_index": 0, "name": "args" },
				{ "kind": "Buffer", "metal_index": 1, "descriptor": { "set": 0, "binding": 0 }, "member": 1, "param_index": 1, "name": "out" },
				{ "kind": "ArgumentBuffer", "metal_index": 0, "param_index": 0, "name": "args", "address_space": "constant", "encoded_length": 32, "alignment": 8, "requires": [ "buffer_memory", "resource_heap" ], "members": [ { "name": "readable", "kind": "Texture", "id": 0, "array_length": 1, "offset": 0, "size": 8, "descriptor": { "set": 0, "binding": 1 }, "descriptor_type": "SampledImage", "texture_access": "Read" }, { "name": "writable", "kind": "Texture", "id": 1, "array_length": 1, "offset": 8, "size": 8, "descriptor": { "set": 0, "binding": 2 }, "descriptor_type": "StorageImage", "texture_access": "Write" }, { "name": "sampled", "kind": "Texture", "id": 2, "array_length": 1, "offset": 16, "size": 8, "descriptor": { "set": 0, "binding": 3 }, "descriptor_type": "SampledImage", "texture_access": "Sample" }, { "name": "sampling", "kind": "Sampler", "id": 3, "array_length": 1, "offset": 24, "size": 8, "descriptor": { "set": 0, "binding": 4 }, "descriptor_type": "Sampler" } ] }
			],
			"embedded_samplers": []
		},
		{
			"name": "writeTexture",
			"stage": "compute",
			"local_size": [1, 1, 1],
			"bindings": [
				{ "kind": "Buffer", "metal_index": 0, "descriptor": { "set": 0, "binding": 0 }, "member": 0, "param_index": 0, "name": "args" },
				{ "kind": "ArgumentBuffer", "metal_index": 0, "param_index": 0, "name": "args", "address_space": "constant", "encoded_length": 32, "alignment": 8, "requires": [ "buffer_memory", "resource_heap" ], "members": [ { "name": "readable", "kind": "Texture", "id": 0, "array_length": 1, "offset": 0, "size": 8, "descriptor": { "set": 0, "binding": 1 }, "descriptor_type": "SampledImage", "texture_access": "Read" }, { "name": "writable", "kind": "Texture", "id": 1, "array_length": 1, "offset": 8, "size": 8, "descriptor": { "set": 0, "binding": 2 }, "descriptor_type": "StorageImage", "texture_access": "Write" }, { "name": "sampled", "kind": "Texture", "id": 2, "array_length": 1, "offset": 16, "size": 8, "descriptor": { "set": 0, "binding": 3 }, "descriptor_type": "SampledImage", "texture_access": "Sample" }, { "name": "sampling", "kind": "Sampler", "id": 3, "array_length": 1, "offset": 24, "size": 8, "descriptor": { "set": 0, "binding": 4 }, "descriptor_type": "Sampler" } ] }
			],
			"embedded_samplers": []
		},
		{
			"name": "cover",
			"stage": "vertex",
			"local_size": [1, 1, 1],
			"bindings": [
			],
			"embedded_samplers": []
		},
		{
			"name": "sampleTexture",
			"stage": "fragment",
			"local_size": [1, 1, 1],
			"bindings": [
				{ "kind": "Buffer", "metal_index": 0, "descriptor": { "set": 1, "binding": 0 }, "member": 0, "param_index": 0, "name": "args" },
				{ "kind": "ArgumentBuffer", "metal_index": 0, "param_index": 0, "name": "args", "address_space": "constant", "encoded_length": 32, "alignment": 8, "requires": [ "buffer_memory", "resource_heap" ], "members": [ { "name": "readable", "kind": "Texture", "id": 0, "array_length": 1, "offset": 0, "size": 8, "descriptor": { "set": 1, "binding": 1 }, "descriptor_type": "SampledImage", "texture_access": "Read" }, { "name": "writable", "kind": "Texture", "id": 1, "array_length": 1, "offset": 8, "size": 8, "descriptor": { "set": 1, "binding": 2 }, "descriptor_type": "StorageImage", "texture_access": "Write" }, { "name": "sampled", "kind": "Texture", "id": 2, "array_length": 1, "offset": 16, "size": 8, "descriptor": { "set": 1, "binding": 3 }, "descriptor_type": "SampledImage", "texture_access": "Sample" }, { "name": "sampling", "kind": "Sampler", "id": 3, "array_length": 1, "offset": 24, "size": 8, "descriptor": { "set": 1, "binding": 4 }, "descriptor_type": "Sampler" } ] }
			],
			"embedded_samplers": []
		}
	]
}
)JSON";
