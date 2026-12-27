// Copyright (C) 2026 Lubos Dolezel
#pragma once

#include <indium/translation-cache.private.hpp>
#include <indium/translation-record.private.hpp>

#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace Indium {
	/**
	 * Gives a library's AIR to Iridium once per user, not once per process: the SPIR-V and the function
	 * descriptions Iridium returns are kept in files in the user's cache directory, next to the in-memory
	 * TranslationCache that answers repeats within a process.
	 *
	 * What goes into the key is everything the result depends on. Iridium::translate() is a function of the
	 * AIR bytes alone (a function's constants are SPIR-V specialization constants applied later, and the
	 * device's features are applied to the module afterwards, by PrivateLibrary), so the key covers:
	 *  - the AIR bytes (their SHA-256),
	 *  - the translator: a hash of Iridium's sources and of the LLVM version it was built against, made at
	 *    build time, so a rebuilt translator never reads what an older one stored, and the host's word size
	 *    and byte order.
	 * The record layout version is not in the key: it is in the record and in the name of the directory the
	 * files are in. A key is the file's name, and the same value is written inside the file, so a renamed or
	 * copied file misses instead of answering for another library.
	 *
	 * The files are untrusted input: a file is used only if it belongs to this user and cannot be written by
	 * others, its checksum matches and every field decodes within bounds. Anything else is deleted and the
	 * library is translated again. A failed translation is never written to disk; the process remembers it, so
	 * that threads waiting for the library do not each try again.
	 *
	 * Files are written to a temporary name and renamed, so a reader sees a whole file or none, and a torn
	 * write from a crash is caught by the checksum (so there is no fsync). Entries are immutable and
	 * content-addressed, so concurrent writers of one key write identical bytes and need no lock. The total
	 * size is kept under a cap by deleting the files least recently used first; one process at a time does
	 * that, under an advisory lock.
	 */
	class TranslationStore {
	public:
		struct Options {
			/** Where the files go. Empty: nothing is read or written on disk. */
			std::string directory;
			/** The cap on the total size of the files; zero turns the disk store off. */
			uint64_t maxBytes = defaultMaxBytes;
			/** Identifies the translator that produced the entries (see above). */
			std::string translatorId;
			/** Log a line of statistics to stderr when the process exits (the shared store only). */
			bool logStats = false;
		};

		struct Stats {
			uint64_t memoryHits = 0;      // answered by the in-memory cache
			uint64_t diskHits = 0;        // read from a file
			uint64_t translations = 0;    // translated by Iridium
			uint64_t failures = 0;        // translations that failed (not stored)
			uint64_t rejected = 0;        // files that failed validation and were deleted
			uint64_t stored = 0;          // files written
			uint64_t bytesRead = 0;
			uint64_t bytesWritten = 0;
			uint64_t evicted = 0;         // files deleted to stay under the cap
			uint64_t translateNanos = 0;  // spent translating
			uint64_t loadNanos = 0;       // spent reading, checking and decoding files
			uint64_t savedNanos = 0;      // what the files that were read took to translate, minus loadNanos for them
		};

		static constexpr uint64_t defaultMaxBytes = 512ull * 1024 * 1024;

		TranslationStore(const Options& options, TranslationCache& memory);

		/** The store of this process: the user's directory (or the environment's), and TranslationCache::shared(). */
		static TranslationStore& shared();

		/**
		 * The options the environment and the user's cache directory give:
		 *  - INDIUM_PIPELINE_CACHE_DIR set to "" or "off" turns every disk cache off (the kill switch that
		 *    predates this store); INDIUM_TRANSLATION_CACHE_DIR does the same for this store alone, and
		 *    names its directory otherwise;
		 *  - else the directory is "translations" next to the pipeline cache's own ("pipelines"), which is
		 *    inside INDIUM_PIPELINE_CACHE_DIR when that names a directory, else under the user's cache directory;
		 *  - INDIUM_TRANSLATION_CACHE_MAX_MB is the cap in MiB (0 turns the store off);
		 *  - INDIUM_CACHE_STATS=1 prints a line of statistics at exit.
		 */
		static Options defaultOptions();

		/**
		 * The SPIR-V and function descriptions for a library's AIR, from memory, from a file or from Iridium (in
		 * that order). Returns nullptr if Iridium cannot translate it, with its reason in `errorMessage`.
		 */
		std::shared_ptr<const TranslationCache::Entry> translate(const void* data, size_t length, std::string* errorMessage = nullptr);

		/** The key of a library's AIR for a translator. */
		static Sha256Digest keyFor(const std::string& translatorId, const void* data, size_t length);

		/** The file of a key (empty if the disk store is off). */
		std::string pathFor(const Sha256Digest& key) const;

		bool persistent() const { return !_directory.empty(); };
		Stats stats() const;

		/** The statistics as the line printed at exit. */
		std::string statsLine() const;

		/** The id of the translator this binary was built with. */
		static std::string builtInTranslatorId();

	private:
		TranslationCache& _memory;
		std::string _directory;         // empty: the disk store is off (set once, by the constructor)
		std::string _versionDirectory;  // files of this translator are in here
		uint64_t _maxBytes;
		std::string _translatorId;
		bool _logStats;

		std::atomic<uint64_t> _memoryHits { 0 }, _diskHits { 0 }, _translations { 0 }, _failures { 0 }, _rejected { 0 }, _stored { 0 };
		std::atomic<uint64_t> _bytesRead { 0 }, _bytesWritten { 0 }, _evicted { 0 };
		std::atomic<uint64_t> _translateNanos { 0 }, _loadNanos { 0 }, _savedNanos { 0 };

		std::mutex _failedMutex;
		std::map<Sha256Digest, std::string> _failed;  // why Iridium could not translate a library, by the SHA-256 of its AIR

		std::mutex _mutex;  // guards the members below
		bool _writable = true;  // false once a write failed: files are still read
		bool _versionDirectoryMade = false;
		uint64_t _bytesSinceScan = 0;
		bool _scanned = false;

		// an flock on the key's lock file, held while the library is translated
		struct FileLock {
			int fd = -1;
			FileLock() = default;
			FileLock(FileLock&& other): fd(other.fd) { other.fd = -1; }
			~FileLock();
		};
		FileLock lockFile(const Sha256Digest& key);
		bool ensureVersionDirectory(bool again = false);  // with _mutex held
		bool hasFailed(const Sha256Digest& memoryKey, std::string* errorMessage);

		std::shared_ptr<const TranslationCache::Entry> load(const Sha256Digest& key);
		void store(const Sha256Digest& key, const TranslationCache::Entry& entry, uint64_t translateNanos);
		void evictIfNeeded();
		static void logOff(const std::string& reason);
	};
};
