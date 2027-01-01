// Copyright (C) 2026 Lubos Dolezel
#pragma once

#include <indium/sha256.private.hpp>
#include <indium/translation-cache.private.hpp>

#include <cstddef>
#include <cstdint>
#include <vector>

namespace Indium::TranslationRecord {
	/** A file of another layout version is not read; a change to what the record holds bumps it. */
	// Layout 18 combines patch, imageblock and mesh metadata with recursive argument
	// reflection, required function constants and dispatch-time stage-in regions.
	// Sampler and atomic-image binding metadata is derived from the module at load time.
	// Layout 19 invalidates raster order translations made with the GLSL450 memory model.
	// Layout 20 adds the specialization constant of get_num_samples().
	constexpr uint32_t layoutVersion = 20;

	/**
	 * What a cache file holds: a header (magic, layout version, the key the record is for, the size and
	 * SHA-256 of the payload, how long the translation took) and a payload of the SPIR-V followed by the
	 * function descriptions. Integers are little-endian and sizes are 64 bits wide, so records do not
	 * depend on the host that wrote them.
	 *
	 * Every field of Iridium's OutputInfo is written: the encoder binds each struct's members by name, so
	 * it stops compiling when Iridium adds a field.
	 */
	std::vector<uint8_t> encode(const Sha256Digest& key, const TranslationCache::Entry& entry, uint64_t translateNanos);

	/**
	 * Checks `bytes` and decodes them. Returns false for anything that is not a valid record for `key`:
	 * another layout version, another key, a size or checksum that does not match, a field that does not
	 * fit in what is left, an enumerator Iridium does not have, bytes after the last field, or a module that
	 * is not SPIR-V. `entry` is only touched when the result is true.
	 */
	bool decode(const Sha256Digest& key, const uint8_t* bytes, size_t size, TranslationCache::Entry& entry, uint64_t& translateNanos);
};
