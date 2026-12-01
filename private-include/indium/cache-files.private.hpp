// Copyright (C) 2026 Lubos Dolezel
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

/**
 * What the on-disk caches (the pipeline cache and the translation store) share: little-endian fields,
 * owner-only directories and files, and writing a file so that a reader sees all of it or none of it.
 */
namespace Indium::CacheFiles {
	void put32(uint8_t* out, uint32_t value);
	void put64(uint8_t* out, uint64_t value);
	uint32_t get32(const uint8_t* in);
	uint64_t get64(const uint8_t* in);

	std::string hex(const uint8_t* bytes, size_t count);

	/**
	 * mkdir -p, owner-only for what it creates.
	 */
	bool makeDirectories(const std::string& path);

	/**
	 * The directory is a real directory (not a link) that only this user can change.
	 */
	bool directoryIsPrivate(const std::string& path);

	/**
	 * Reads a whole regular file that belongs to this user and cannot be written by others, without
	 * following a link. Anything else, a file smaller than `minSize` or larger than `maxSize`, and a
	 * file that cannot be read in full is Invalid; a file that is not there, or is a link, is Missing.
	 */
	enum class ReadResult { Missing, Invalid, Ok };
	ReadResult readPrivateFile(const std::string& path, size_t minSize, size_t maxSize, std::vector<uint8_t>& bytes);

	/**
	 * Writes `path` through a temporary file in the same directory that is renamed over it, so that a
	 * reader (or a crash) never sees half a file. The file is owner-only. Returns false if it could not
	 * be written; the temporary file is removed then.
	 */
	bool writeFileAtomically(const std::string& path, const uint8_t* bytes, size_t size);

	/**
	 * The directory under the user's cache directory that holds all of Indium's caches
	 * (confstr(_CS_DARWIN_USER_CACHE_DIR) on Darwin, falling back to ~/Library/Caches; XDG_CACHE_HOME or
	 * ~/.cache elsewhere), or an empty string if there is none.
	 */
	std::string userCacheRoot();
};
