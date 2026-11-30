// Copyright (C) 2026 Lubos Dolezel

#include <indium/cache-files.private.hpp>

#include <atomic>
#include <cerrno>
#include <cstdlib>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

void Indium::CacheFiles::put32(uint8_t* out, uint32_t value) {
	for (int i = 0; i < 4; ++i) {
		out[i] = static_cast<uint8_t>(value >> (i * 8));
	}
};

void Indium::CacheFiles::put64(uint8_t* out, uint64_t value) {
	for (int i = 0; i < 8; ++i) {
		out[i] = static_cast<uint8_t>(value >> (i * 8));
	}
};

uint32_t Indium::CacheFiles::get32(const uint8_t* in) {
	uint32_t value = 0;
	for (int i = 0; i < 4; ++i) {
		value |= uint32_t(in[i]) << (i * 8);
	}
	return value;
};

uint64_t Indium::CacheFiles::get64(const uint8_t* in) {
	uint64_t value = 0;
	for (int i = 0; i < 8; ++i) {
		value |= uint64_t(in[i]) << (i * 8);
	}
	return value;
};

std::string Indium::CacheFiles::hex(const uint8_t* bytes, size_t count) {
	static const char digits[] = "0123456789abcdef";
	std::string out;
	for (size_t i = 0; i < count; ++i) {
		out += digits[bytes[i] >> 4];
		out += digits[bytes[i] & 15];
	}
	return out;
};

bool Indium::CacheFiles::makeDirectories(const std::string& path) {
	std::string partial;
	size_t position = 0;
	while (position <= path.size()) {
		size_t slash = path.find('/', position);
		if (slash == std::string::npos) {
			slash = path.size();
		}
		partial = path.substr(0, slash);
		if (!partial.empty() && mkdir(partial.c_str(), 0700) != 0 && errno != EEXIST) {
			return false;
		}
		position = slash + 1;
	}
	return true;
};

bool Indium::CacheFiles::directoryIsPrivate(const std::string& path) {
	struct stat info;
	if (lstat(path.c_str(), &info) != 0 || !S_ISDIR(info.st_mode)) {
		return false;
	}
	return info.st_uid == geteuid() && (info.st_mode & (S_IWGRP | S_IWOTH)) == 0;
};

Indium::CacheFiles::ReadResult Indium::CacheFiles::readPrivateFile(const std::string& path, size_t minSize, size_t maxSize, std::vector<uint8_t>& bytes) {
	int fd = open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (fd < 0) {
		// not there, or a link (O_NOFOLLOW): nothing to read, and nothing of ours to remove
		return ReadResult::Missing;
	}

	bool valid = false;
	struct stat info;
	if (fstat(fd, &info) == 0 && S_ISREG(info.st_mode) && info.st_uid == geteuid() && (info.st_mode & (S_IWGRP | S_IWOTH)) == 0 &&
		info.st_size >= static_cast<off_t>(minSize) && static_cast<uint64_t>(info.st_size) <= maxSize) {
		bytes.resize(info.st_size);
		size_t done = 0;
		while (done < bytes.size()) {
			ssize_t count = read(fd, bytes.data() + done, bytes.size() - done);
			if (count < 0 && errno == EINTR) {
				continue;
			}
			if (count <= 0) {
				break;
			}
			done += count;
		}
		valid = done == bytes.size();
	}
	close(fd);
	return valid ? ReadResult::Ok : ReadResult::Invalid;
};

bool Indium::CacheFiles::writeFileAtomically(const std::string& path, const uint8_t* bytes, size_t size) {
	static std::atomic<uint32_t> counter { 0 };
	std::string temporary = path + ".tmp." + std::to_string(getpid()) + "." + std::to_string(counter++);
	int fd = open(temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
	if (fd < 0) {
		return false;
	}
	size_t done = 0;
	bool ok = true;
	while (done < size) {
		ssize_t count = write(fd, bytes + done, size - done);
		if (count < 0 && errno == EINTR) {
			continue;
		}
		if (count <= 0) {
			ok = false;
			break;
		}
		done += count;
	}
	ok = (close(fd) == 0) && ok;
	if (!ok || rename(temporary.c_str(), path.c_str()) != 0) {
		unlink(temporary.c_str());
		return false;
	}
	return true;
};

std::string Indium::CacheFiles::userCacheRoot() {
	std::string root;
#if defined(_CS_DARWIN_USER_CACHE_DIR)
	char buffer[1024];
	size_t length = confstr(_CS_DARWIN_USER_CACHE_DIR, buffer, sizeof(buffer));
	if (length > 1 && length <= sizeof(buffer)) {
		root = buffer;
		while (root.size() > 1 && root.back() == '/') {
			root.pop_back();
		}
	}
#endif
	if (root.empty()) {
		auto home = getenv("HOME");
#if defined(__APPLE__)
		// confstr has no answer when the system has no per-user cache directory for this process
		if (home && home[0] == '/') {
			root = std::string(home) + "/Library/Caches";
		}
#else
		if (auto xdg = getenv("XDG_CACHE_HOME"); xdg && xdg[0] == '/') {
			root = xdg;
		} else if (home && home[0] == '/') {
			root = std::string(home) + "/.cache";
		}
#endif
	}
	if (root.empty()) {
		return "";
	}
	return root + "/org.darlinghq.indium";
};
