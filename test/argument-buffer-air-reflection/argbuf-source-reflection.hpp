// Copyright (C) 2026 Lubos Dolezel

#pragma once

constexpr char argbuf_source_reflect_json[] = R"JSON(
{
	"reflection_version": 2,
	"entry_points": [
		{
			"name": "nested",
			"stage": "compute",
			"local_size": [1, 1, 1],
			"bindings": [
				{ "kind": "Buffer", "metal_index": 0, "descriptor": { "set": 0, "binding": 0 }, "member": 0, "param_index": 0, "name": "scene" },
				{ "kind": "ArgumentBuffer", "metal_index": 0, "param_index": 0, "name": "scene", "address_space": "constant", "encoded_length": 48, "alignment": 8, "requires": [ "buffer_memory", "resource_heap" ], "members": [ { "name": "nodes", "kind": "Pointer", "id": 0, "array_length": 1, "offset": 0, "size": 8, "descriptor": { "set": 0, "binding": 0 }, "descriptor_type": "Address", "access": "Read", "nested": { "encoded_length": 24, "alignment": 8, "members": [ { "name": "colors", "kind": "Pointer", "id": 0, "array_length": 1, "offset": 0, "size": 8, "access": "Read" }, { "name": "out", "kind": "Pointer", "id": 1, "array_length": 1, "offset": 8, "size": 8, "access": "ReadWrite" }, { "name": "material", "kind": "Pointer", "id": 2, "array_length": 1, "offset": 16, "size": 8, "access": "Read", "nested": { "encoded_length": 32, "alignment": 16, "members": [ { "name": "tint", "kind": "Data", "id": 0, "array_length": 1, "offset": 0, "size": 16 }, { "name": "tex", "kind": "Texture", "id": 1, "array_length": 1, "offset": 16, "size": 8, "texture_access": "Sample" }, { "name": "smp", "kind": "Sampler", "id": 2, "array_length": 1, "offset": 24, "size": 8 } ] } } ] } }, { "name": "textures", "kind": "Texture", "id": 1, "array_length": 4, "offset": 8, "size": 32, "descriptor": { "set": 0, "binding": 1 }, "descriptor_type": "SampledImage", "texture_access": "Sample" }, { "name": "count", "kind": "Data", "id": 5, "array_length": 1, "offset": 40, "size": 4, "type": "uint" } ] }
			],
			"embedded_samplers": []
		},
		{
			"name": "inlined",
			"stage": "compute",
			"local_size": [1, 1, 1],
			"bindings": [
				{ "kind": "Buffer", "metal_index": 0, "descriptor": { "set": 0, "binding": 0 }, "member": 0, "param_index": 0, "name": "i" },
				{ "kind": "Buffer", "metal_index": 1, "descriptor": { "set": 0, "binding": 0 }, "member": 1, "param_index": 1, "name": "out" },
				{ "kind": "ArgumentBuffer", "metal_index": 0, "param_index": 0, "name": "i", "address_space": "constant", "encoded_length": 48, "alignment": 16, "requires": [ "buffer_memory", "resource_heap" ], "members": [ { "name": "inner.tint", "kind": "Data", "id": 0, "array_length": 1, "offset": 0, "size": 16, "type": "float4" }, { "name": "inner.tex", "kind": "Texture", "id": 1, "array_length": 1, "offset": 16, "size": 8, "descriptor": { "set": 0, "binding": 1 }, "descriptor_type": "SampledImage", "texture_access": "Sample" }, { "name": "inner.smp", "kind": "Sampler", "id": 2, "array_length": 1, "offset": 24, "size": 8, "descriptor": { "set": 0, "binding": 2 }, "descriptor_type": "Sampler" }, { "name": "scale", "kind": "Data", "id": 3, "array_length": 1, "offset": 32, "size": 4, "type": "float" } ] }
			],
			"embedded_samplers": []
		},
		{
			"name": "writes",
			"stage": "compute",
			"local_size": [1, 1, 1],
			"bindings": [
				{ "kind": "Buffer", "metal_index": 0, "descriptor": { "set": 0, "binding": 0 }, "member": 0, "param_index": 0, "name": "m" },
				{ "kind": "Buffer", "metal_index": 1, "descriptor": { "set": 0, "binding": 0 }, "member": 1, "param_index": 1, "name": "src" },
				{ "kind": "ArgumentBuffer", "metal_index": 0, "param_index": 0, "name": "m", "address_space": "device", "encoded_length": 32, "alignment": 16, "requires": [ "buffer_memory", "resource_heap" ], "members": [ { "name": "tint", "kind": "Data", "id": 0, "array_length": 1, "offset": 0, "size": 16, "type": "float4" }, { "name": "tex", "kind": "Texture", "id": 1, "array_length": 1, "offset": 16, "size": 8, "descriptor": { "set": 0, "binding": 1 }, "descriptor_type": "SampledImage", "texture_access": "Sample" }, { "name": "smp", "kind": "Sampler", "id": 2, "array_length": 1, "offset": 24, "size": 8, "descriptor": { "set": 0, "binding": 2 }, "descriptor_type": "Sampler" } ] },
				{ "kind": "ArgumentBuffer", "metal_index": 1, "param_index": 1, "name": "src", "address_space": "constant", "encoded_length": 32, "alignment": 16, "requires": [ "buffer_memory", "resource_heap" ], "members": [ { "name": "tint", "kind": "Data", "id": 0, "array_length": 1, "offset": 0, "size": 16, "type": "float4" }, { "name": "tex", "kind": "Texture", "id": 1, "array_length": 1, "offset": 16, "size": 8, "descriptor": { "set": 0, "binding": 3 }, "descriptor_type": "SampledImage", "texture_access": "Sample" }, { "name": "smp", "kind": "Sampler", "id": 2, "array_length": 1, "offset": 24, "size": 8, "descriptor": { "set": 0, "binding": 4 }, "descriptor_type": "Sampler" } ] }
			],
			"embedded_samplers": []
		},
		{
			"name": "quadVertex",
			"stage": "vertex",
			"local_size": [1, 1, 1],
			"bindings": [
				{ "kind": "StageOutput", "location": 0, "name": "uv", "type": "float2" }
			],
			"embedded_samplers": []
		},
		{
			"name": "shade",
			"stage": "fragment",
			"local_size": [1, 1, 1],
			"bindings": [
				{ "kind": "StageInput", "location": 0, "name": "uv", "type": "float2" },
				{ "kind": "Buffer", "metal_index": 0, "descriptor": { "set": 1, "binding": 0 }, "member": 0, "param_index": 1, "name": "scene" },
				{ "kind": "ArgumentBuffer", "metal_index": 0, "param_index": 1, "name": "scene", "address_space": "constant", "encoded_length": 48, "alignment": 8, "requires": [ "buffer_memory", "resource_heap" ], "members": [ { "name": "nodes", "kind": "Pointer", "id": 0, "array_length": 1, "offset": 0, "size": 8, "descriptor": { "set": 1, "binding": 0 }, "descriptor_type": "Address", "access": "Read", "nested": { "encoded_length": 24, "alignment": 8, "members": [ { "name": "colors", "kind": "Pointer", "id": 0, "array_length": 1, "offset": 0, "size": 8, "access": "Read" }, { "name": "out", "kind": "Pointer", "id": 1, "array_length": 1, "offset": 8, "size": 8, "access": "ReadWrite" }, { "name": "material", "kind": "Pointer", "id": 2, "array_length": 1, "offset": 16, "size": 8, "access": "Read", "nested": { "encoded_length": 32, "alignment": 16, "members": [ { "name": "tint", "kind": "Data", "id": 0, "array_length": 1, "offset": 0, "size": 16 }, { "name": "tex", "kind": "Texture", "id": 1, "array_length": 1, "offset": 16, "size": 8, "texture_access": "Sample" }, { "name": "smp", "kind": "Sampler", "id": 2, "array_length": 1, "offset": 24, "size": 8 } ] } } ] } }, { "name": "textures", "kind": "Texture", "id": 1, "array_length": 4, "offset": 8, "size": 32, "descriptor": { "set": 1, "binding": 1 }, "descriptor_type": "SampledImage", "texture_access": "Sample" }, { "name": "count", "kind": "Data", "id": 5, "array_length": 1, "offset": 40, "size": 4, "type": "uint" } ] }
			],
			"embedded_samplers": []
		}
	]
}
)JSON";
