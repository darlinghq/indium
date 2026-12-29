// Copyright (C) 2026 Lubos Dolezel

#include <indium/translation-store.private.hpp>
#include <iridium/stage-in-region.private.hpp>
#include <indium/cache-files.private.hpp>
#include <indium/pipeline-cache.private.hpp>
#include <record-id.hpp>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>

#include <dirent.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

namespace {

using namespace Indium::CacheFiles;

constexpr char fileSuffix[] = ".indtr";
constexpr time_t staleTemporaryAge = 60 * 60;

uint64_t nanosSince(std::chrono::steady_clock::time_point start) {
	return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count();
}

Indium::Sha256Digest deriveKey(const std::string& translatorId, const Indium::Sha256Digest& dataDigest) {
	// the digest has a fixed size, so the id and the digest cannot trade bytes
	Indium::Sha256 hash;
	hash.update(translatorId.data(), translatorId.size());
	hash.update(dataDigest.data(), dataDigest.size());
	return hash.finish();
}

std::string formatMillis(uint64_t nanos) {
	char buffer[32];
	snprintf(buffer, sizeof(buffer), "%.1f ms", nanos / 1e6);
	return buffer;
}

std::string formatBytes(uint64_t bytes) {
	char buffer[32];
	snprintf(buffer, sizeof(buffer), "%.1f KiB", bytes / 1024.0);
	return buffer;
}

// The translations of this process that are under way, one lock per key
class InFlightTable {
public:
	void enter(const Indium::Sha256Digest& key) {
		Slot* slot;
		{
			std::scoped_lock lock(_mutex);
			slot = &_slots[key];
			++slot->users;
		}
		slot->mutex.lock();
	}

	void leave(const Indium::Sha256Digest& key) {
		std::scoped_lock lock(_mutex);
		auto found = _slots.find(key);
		found->second.mutex.unlock();
		if (--found->second.users == 0) {
			_slots.erase(found);
		}
	}

private:
	struct Slot {
		std::mutex mutex;
		int users = 0;
	};
	std::mutex _mutex;
	std::map<Indium::Sha256Digest, Slot> _slots;  // nodes do not move, so a waiter can hold its slot's mutex
};

InFlightTable& inFlightTable() {
	static auto* table = new InFlightTable;
	return *table;
}

class InFlight {
public:
	explicit InFlight(const Indium::Sha256Digest& key): _key(key) { inFlightTable().enter(key); }
	~InFlight() { inFlightTable().leave(_key); }
	InFlight(const InFlight&) = delete;
	InFlight& operator=(const InFlight&) = delete;

private:
	Indium::Sha256Digest _key;
};

// Deletes a lock file unless somebody holds it
void removeIfNotHeld(const std::string& path) {
	int fd = open(path.c_str(), O_RDWR | O_NOFOLLOW | O_CLOEXEC);
	if (fd < 0) {
		return;
	}
	if (flock(fd, LOCK_EX | LOCK_NB) == 0) {
		unlink(path.c_str());
		flock(fd, LOCK_UN);
	}
	close(fd);
}

bool isOff(const char* value) {
	return !value[0] || strcmp(value, "off") == 0;
}

}

std::string Indium::TranslationStore::builtInTranslatorId() {
	// libiridium's own id (its sources, flags and LLVM, built and loaded), the record encoder's, and the host's
	// word size and byte order
	uint16_t order = 1;
	return Iridium::translatorId() + "+" + INDIUM_RECORD_ID + "-" + std::to_string(sizeof(void*) * 8) + (*reinterpret_cast<uint8_t*>(&order) == 1 ? "le" : "be");
};

Indium::Sha256Digest Indium::TranslationStore::keyFor(const std::string& translatorId, const void* data, size_t length) {
	return deriveKey(translatorId, Sha256::of(data, length));
};

Indium::TranslationStore::Options Indium::TranslationStore::defaultOptions() {
	Options options;
	options.translatorId = builtInTranslatorId();
	if (auto cap = getenv("INDIUM_TRANSLATION_CACHE_MAX_MB")) {
		char* end = nullptr;
		unsigned long long megabytes = strtoull(cap, &end, 10);
		if (cap[0] && !*end && megabytes <= (1ull << 40)) {
			options.maxBytes = megabytes << 20;
		} else {
			fprintf(stderr, "indium: INDIUM_TRANSLATION_CACHE_MAX_MB=%s is not a number of MiB; using %llu\n", cap, (unsigned long long)(defaultMaxBytes >> 20));
		}
	}
	if (auto stats = getenv("INDIUM_CACHE_STATS")) {
		options.logStats = !isOff(stats) && strcmp(stats, "0") != 0;
	}

	auto pipelines = getenv("INDIUM_PIPELINE_CACHE_DIR");
	auto own = getenv("INDIUM_TRANSLATION_CACHE_DIR");
	if (pipelines && isOff(pipelines)) {
		return options;
	}
	if (own) {
		options.directory = isOff(own) ? "" : own;
	} else if (pipelines) {
		options.directory = std::string(pipelines) + "/translations";
	} else if (auto root = userCacheRoot(); !root.empty()) {
		options.directory = root + "/translations";
	}
	return options;
};

Indium::TranslationStore& Indium::TranslationStore::shared() {
	static auto* store = [] {
		auto* made = new TranslationStore(defaultOptions(), TranslationCache::shared());
		if (made->_logStats) {
			std::atexit([] { fprintf(stderr, "%s\n%s\n", shared().statsLine().c_str(), PipelineCache::statsLine().c_str()); });
		}
		return made;
	}();
	return *store;
};

Indium::TranslationStore::TranslationStore(const Options& options, TranslationCache& memory):
	_memory(memory),
	_directory(options.directory),
	_maxBytes(options.maxBytes),
	_translatorId(options.translatorId),
	_logStats(options.logStats)
{
	if (_maxBytes == 0) {
		_directory.clear();
	}
	if (_directory.empty()) {
		return;
	}
	if (!makeDirectories(_directory) || !directoryIsPrivate(_directory)) {
		logOff("the directory " + _directory + " cannot be created or is not private to this user");
		_directory.clear();
		return;
	}
	auto id = Sha256::of(_translatorId.data(), _translatorId.size());
	_versionDirectory = _directory + "/v" + std::to_string(TranslationRecord::layoutVersion) + "-" + hex(id.data(), 8);
};

bool Indium::TranslationStore::ensureVersionDirectory(bool again) {
	if (!_versionDirectoryMade || again) {
		if (!makeDirectories(_versionDirectory)) {
			return false;
		}
		_versionDirectoryMade = true;
	}
	return true;
};

void Indium::TranslationStore::logOff(const std::string& reason) {
	fprintf(stderr, "indium: translated libraries are not cached on disk: %s\n", reason.c_str());
};

std::string Indium::TranslationStore::pathFor(const Sha256Digest& key) const {
	if (_versionDirectory.empty() || _directory.empty()) {
		return "";
	}
	return _versionDirectory + "/" + hex(key.data(), key.size()) + fileSuffix;
};

std::shared_ptr<const Indium::TranslationCache::Entry> Indium::TranslationStore::translate(const void* data, size_t length, std::string* errorMessage) {
	auto memoryKey = Sha256::of(data, length);
	if (auto found = _memory.find(memoryKey)) {
		++_memoryHits;
		return found;
	}

	if (hasFailed(memoryKey, errorMessage)) {
		return nullptr;
	}

	auto key = deriveKey(_translatorId, memoryKey);
	if (auto loaded = load(key)) {
		return _memory.insert(memoryKey, loaded);
	}

	// One translation of a library at a time, across threads and across processes, so that N requests for a
	// library that nobody has translated cost one translation (minutes, for some libraries), not N: whoever
	// comes second waits, then finds the first one's result.
	InFlight inFlight(key);
	FileLock fileLock = lockFile(key);
	if (auto found = _memory.peek(memoryKey)) {
		++_memoryHits;
		return found;
	}
	if (hasFailed(memoryKey, errorMessage)) {
		return nullptr;
	}
	if (auto loaded = load(key)) {
		return _memory.insert(memoryKey, loaded);
	}

	auto start = std::chrono::steady_clock::now();
	size_t translatedSize = 0;
	auto fresh = std::make_shared<TranslationCache::Entry>();
	std::string reason;
	void* translatedData = Iridium::translateWithStageInRegionBuffer(data, length, translatedSize, fresh->outputInfo,
		&reason);

	// translate() returns nullptr on failure, and a failed translation reports a zero output size, so
	// there is no module to hand PrivateLibrary: it would call vkCreateShaderModule with a null pointer
	// and abort() there, a crash a long way from the translation that failed. A failure is remembered for
	// the life of the process, so that the threads that waited for this one do not each try again, and
	// never written to disk.
	if (!translatedData) {
		++_failures;
		std::scoped_lock lock(_failedMutex);
		_failed.emplace(memoryKey, reason);
		if (errorMessage) {
			*errorMessage = reason;
		}
		return nullptr;
	}
	fresh->spirv.assign(static_cast<const uint8_t*>(translatedData), static_cast<const uint8_t*>(translatedData) + translatedSize);
	free(translatedData);
	uint64_t nanos = nanosSince(start);
	++_translations;
	_translateNanos += nanos;

	store(key, *fresh, nanos);
	return _memory.insert(memoryKey, fresh);
};

bool Indium::TranslationStore::hasFailed(const Sha256Digest& memoryKey, std::string* errorMessage) {
	std::scoped_lock lock(_failedMutex);
	auto found = _failed.find(memoryKey);
	if (found == _failed.end()) {
		return false;
	}
	if (errorMessage) {
		*errorMessage = found->second;
	}
	return true;
};

Indium::TranslationStore::FileLock Indium::TranslationStore::lockFile(const Sha256Digest& key) {
	FileLock lock;
	if (_directory.empty()) {
		return lock;
	}
	{
		std::scoped_lock guard(_mutex);
		if (!_writable || !ensureVersionDirectory()) {
			return lock;
		}
	}
	auto path = pathFor(key) + ".lock";
	// A lock file that was deleted while this waited (the scan that removes stale ones only deletes one it
	// holds) is another file than the one the next process creates, so the lock only counts if the name still
	// leads to the file that was locked.
	for (int attempt = 0; attempt < 100; ++attempt) {
		int fd = open(path.c_str(), O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
		if (fd < 0) {
			break;
		}
		// released when the process dies, so a crashed translator cannot hold the others up
		while (flock(fd, LOCK_EX) != 0 && errno == EINTR) {
		}
		struct stat held, named;
		if (fstat(fd, &held) == 0 && stat(path.c_str(), &named) == 0 && held.st_ino == named.st_ino && held.st_dev == named.st_dev) {
			lock.fd = fd;
			break;
		}
		close(fd);
	}
	return lock;
};

Indium::TranslationStore::FileLock::~FileLock() {
	if (fd >= 0) {
		flock(fd, LOCK_UN);
		close(fd);
	}
};

std::shared_ptr<const Indium::TranslationCache::Entry> Indium::TranslationStore::load(const Sha256Digest& key) {
	auto path = pathFor(key);
	if (path.empty()) {
		return nullptr;
	}
	auto start = std::chrono::steady_clock::now();

	std::vector<uint8_t> bytes;
	auto result = readPrivateFile(path, 1, _maxBytes, bytes);
	if (result == ReadResult::Missing) {
		return nullptr;
	}
	auto entry = std::make_shared<TranslationCache::Entry>();
	uint64_t translateNanos = 0;
	if (result != ReadResult::Ok || !TranslationRecord::decode(key, bytes.data(), bytes.size(), *entry, translateNanos)) {
		unlink(path.c_str());
		++_rejected;
		return nullptr;
	}
	// a file in use is not the next one to be evicted
	utimes(path.c_str(), nullptr);

	uint64_t loadNanos = nanosSince(start);
	++_diskHits;
	_bytesRead += bytes.size();
	_loadNanos += loadNanos;
	_savedNanos += translateNanos > loadNanos ? translateNanos - loadNanos : 0;
	return entry;
};

void Indium::TranslationStore::store(const Sha256Digest& key, const TranslationCache::Entry& entry, uint64_t translateNanos) {
	if (_directory.empty()) {
		return;
	}
	auto bytes = TranslationRecord::encode(key, entry, translateNanos);
	if (bytes.size() > _maxBytes) {
		return;
	}

	std::scoped_lock lock(_mutex);
	if (!_writable) {
		return;
	}
	auto path = pathFor(key);
	bool written = false;
	// the directory is made on first use, and again if somebody removed it meanwhile
	for (int attempt = 0; attempt < 2 && !written; ++attempt) {
		if (!ensureVersionDirectory(attempt > 0)) {
			_writable = false;
			logOff("cannot create " + _versionDirectory);
			return;
		}
		written = writeFileAtomically(path, bytes.data(), bytes.size());
	}
	if (!written) {
		_writable = false;
		logOff("cannot write " + path);
		return;
	}
	++_stored;
	_bytesWritten += bytes.size();
	_bytesSinceScan += bytes.size();
	if (!_scanned || _bytesSinceScan >= _maxBytes / 8) {
		_scanned = true;
		_bytesSinceScan = 0;
		evictIfNeeded();
	}
};

// Deletes the files used least recently until what is left is 90% of the cap, and the temporary files of
// writers that died. Files of other translators are in other directories and are ordinary candidates:
// nothing reads them, so they are the oldest. One process at a time does this.
void Indium::TranslationStore::evictIfNeeded() {
	int lockFd = open((_directory + "/.evict.lock").c_str(), O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
	if (lockFd < 0) {
		return;
	}
	if (flock(lockFd, LOCK_EX | LOCK_NB) != 0) {
		close(lockFd);
		return;
	}

	struct Candidate {
		std::string path;
		time_t modified;
		uint64_t size;
	};
	std::vector<Candidate> files;
	uint64_t total = 0;
	time_t now = time(nullptr);

	if (DIR* root = opendir(_directory.c_str())) {
		while (auto versionEntry = readdir(root)) {
			std::string versionName = versionEntry->d_name;
			struct stat info;
			if (versionName[0] == '.' || fstatat(dirfd(root), versionName.c_str(), &info, AT_SYMLINK_NOFOLLOW) != 0 || !S_ISDIR(info.st_mode)) {
				continue;
			}
			std::string versionPath = _directory + "/" + versionName;
			if (DIR* version = opendir(versionPath.c_str())) {
				while (auto entry = readdir(version)) {
					std::string name = entry->d_name;
					if (fstatat(dirfd(version), name.c_str(), &info, AT_SYMLINK_NOFOLLOW) != 0 || !S_ISREG(info.st_mode)) {
						continue;
					}
					bool lockFile = name.size() > 5 && name.compare(name.size() - 5, 5, ".lock") == 0;
					if (name.find(std::string(fileSuffix) + ".tmp.") != std::string::npos || lockFile) {
						if (now - info.st_mtime > staleTemporaryAge) {
							// a lock file is only deleted by whoever can lock it: one that is held is in use
							if (lockFile) {
								removeIfNotHeld(versionPath + "/" + name);
							} else {
								unlinkat(dirfd(version), name.c_str(), 0);
							}
						}
					} else if (name.size() > sizeof(fileSuffix) - 1 && name.compare(name.size() - (sizeof(fileSuffix) - 1), std::string::npos, fileSuffix) == 0) {
						files.push_back({ versionPath + "/" + name, info.st_mtime, static_cast<uint64_t>(info.st_size) });
						total += info.st_size;
					}
				}
				closedir(version);
			}
		}
		closedir(root);
	}

	if (total > _maxBytes) {
		std::sort(files.begin(), files.end(), [](const Candidate& a, const Candidate& b) { return a.modified < b.modified; });
		uint64_t target = _maxBytes / 10 * 9;
		for (const auto& file: files) {
			if (total <= target) {
				break;
			}
			if (unlink(file.path.c_str()) == 0) {
				total -= file.size;
				++_evicted;
			}
		}
	}

	flock(lockFd, LOCK_UN);
	close(lockFd);
};

Indium::TranslationStore::Stats Indium::TranslationStore::stats() const {
	Stats stats;
	stats.memoryHits = _memoryHits;
	stats.diskHits = _diskHits;
	stats.translations = _translations;
	stats.failures = _failures;
	stats.rejected = _rejected;
	stats.stored = _stored;
	stats.bytesRead = _bytesRead;
	stats.bytesWritten = _bytesWritten;
	stats.evicted = _evicted;
	stats.translateNanos = _translateNanos;
	stats.loadNanos = _loadNanos;
	stats.savedNanos = _savedNanos;
	return stats;
};

std::string Indium::TranslationStore::statsLine() const {
	auto stats = this->stats();
	std::string line = "indium: translation cache: " + std::to_string(stats.memoryHits) + " memory hits, " + std::to_string(stats.diskHits) + " disk hits, " +
		std::to_string(stats.translations) + " translated in " + formatMillis(stats.translateNanos);
	if (stats.failures) {
		line += " (" + std::to_string(stats.failures) + " failed)";
	}
	if (persistent() || stats.stored || stats.bytesRead) {
		line += "; disk: read " + formatBytes(stats.bytesRead) + " in " + formatMillis(stats.loadNanos) + ", wrote " + formatBytes(stats.bytesWritten) + " in " +
			std::to_string(stats.stored) + " files, " + std::to_string(stats.rejected) + " rejected, " + std::to_string(stats.evicted) + " evicted, about " + formatMillis(stats.savedNanos) + " saved";
	} else {
		line += "; disk cache off";
	}
	return line;
};
