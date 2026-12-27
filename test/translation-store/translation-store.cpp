// Copyright (C) 2026 Lubos Dolezel
//
// The translation store, which keeps what Iridium made of a library in the user's cache directory:
//  - a library is translated once: the second request is answered by memory, and a new process (a
//    new store over the same directory) reads the file and gets the same module, not a new translation;
//  - the key follows every input: the AIR bytes (one byte, one byte more), the translator, and the record layout;
//    another translator or another library misses, and a library the store has not seen never hits;
//  - a file that is truncated, flipped, empty, garbage, writable by others, another library's, or a link
//    is dropped and the library translated again, and the file is valid afterwards;
//  - the kill switches (INDIUM_PIPELINE_CACHE_DIR=off, INDIUM_TRANSLATION_CACHE_DIR=off, a cap of 0), the
//    places the store lives, and a directory that cannot be used (one log line, translation still works);
//  - the cap: the files used least recently are deleted first and the total stays under the cap;
//  - threads and processes translating the same libraries at the same time all get the same modules and
//    leave only valid files.
// The processes are this executable run again with "child" as its first argument.

#include <indium/translation-store.private.hpp>
#include <iridium/iridium.hpp>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include <dirent.h>
#include <fcntl.h>
#include <spawn.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace {

using Indium::Sha256;
using Indium::TranslationStore;
using Indium::TranslationCache;

unsigned failures = 0;

void report(bool ok, const std::string& what) {
	std::printf("%s %s\n", ok ? "PASS" : "FAIL", what.c_str());
	failures += !ok;
}

std::vector<uint8_t> readAll(const std::string& path) {
	std::vector<uint8_t> bytes;
	if (auto file = std::fopen(path.c_str(), "rb")) {
		uint8_t buffer[4096];
		size_t count;
		while ((count = std::fread(buffer, 1, sizeof(buffer), file)) > 0) {
			bytes.insert(bytes.end(), buffer, buffer + count);
		}
		std::fclose(file);
	}
	return bytes;
}

void writeAll(const std::string& path, const std::vector<uint8_t>& bytes, mode_t mode = 0600) {
	unlink(path.c_str());
	if (auto file = std::fopen(path.c_str(), "wb")) {
		std::fwrite(bytes.data(), 1, bytes.size(), file);
		std::fclose(file);
		chmod(path.c_str(), mode);
	}
}

bool exists(const std::string& path) {
	struct stat info;
	return lstat(path.c_str(), &info) == 0;
}

// every regular file under `path`, with its size
void walk(const std::string& path, std::vector<std::pair<std::string, uint64_t>>& files) {
	if (auto dir = opendir(path.c_str())) {
		while (auto entry = readdir(dir)) {
			std::string name = entry->d_name;
			if (name == "." || name == "..") {
				continue;
			}
			struct stat info;
			std::string full = path + "/" + name;
			if (lstat(full.c_str(), &info) != 0) {
				continue;
			}
			if (S_ISDIR(info.st_mode)) {
				walk(full, files);
			} else if (S_ISREG(info.st_mode)) {
				files.emplace_back(full, info.st_size);
			}
		}
		closedir(dir);
	}
}

std::vector<std::string> recordFiles(const std::string& directory) {
	std::vector<std::pair<std::string, uint64_t>> files;
	walk(directory, files);
	std::vector<std::string> records;
	for (const auto& [path, size]: files) {
		if (path.size() > 6 && path.compare(path.size() - 6, 6, ".indtr") == 0) {
			records.push_back(path);
		}
	}
	return records;
}

uint64_t totalSize(const std::string& directory) {
	uint64_t total = 0;
	for (const auto& path: recordFiles(directory)) {
		struct stat info;
		if (stat(path.c_str(), &info) == 0) {
			total += info.st_size;
		}
	}
	return total;
}

bool hasTemporaryFiles(const std::string& directory) {
	std::vector<std::pair<std::string, uint64_t>> files;
	walk(directory, files);
	for (const auto& [path, size]: files) {
		if (path.find(".tmp.") != std::string::npos) {
			return true;
		}
	}
	return false;
}

void removeTree(const std::string& path) {
	std::vector<std::pair<std::string, uint64_t>> files;
	walk(path, files);
	for (const auto& [file, size]: files) {
		unlink(file.c_str());
	}
	std::string command = "find '" + path + "' -depth -type d -exec chmod u+rwx {} + -exec rmdir {} + 2>/dev/null";
	if (system(command.c_str()) != 0) {
	}
}

std::string freshDirectory(const std::string& root, const std::string& name) {
	auto path = root + "/" + name;
	removeTree(path);
	return path;
}

std::string hexOf(const Indium::Sha256Digest& digest) {
	std::string out;
	static const char digits[] = "0123456789abcdef";
	for (auto byte: digest) {
		out += digits[byte >> 4];
		out += digits[byte & 15];
	}
	return out;
}

struct Library {
	std::string name;
	std::vector<uint8_t> bytes;
};

std::vector<Library> libraries;

// the module and the names of the functions, as one number
std::string fingerprint(const TranslationCache::Entry& entry) {
	Sha256 hash;
	hash.update(entry.spirv.data(), entry.spirv.size());
	std::vector<std::string> names;
	for (const auto& [name, info]: entry.outputInfo.functionInfos) {
		names.push_back(name + ":" + std::to_string(info.bindings.size()) + ":" + std::to_string(info.arguments.size()));
	}
	std::sort(names.begin(), names.end());
	for (const auto& name: names) {
		hash.update(name.data(), name.size());
	}
	return hexOf(hash.finish());
}

// A store over `directory` with a memory cache of its own: another process, as far as the store can tell.
struct Instance {
	TranslationCache memory;
	TranslationStore store;
	Instance(const std::string& directory, const std::string& translator = "test-translator", uint64_t cap = TranslationStore::defaultMaxBytes):
		store([&] {
			TranslationStore::Options options;
			options.directory = directory;
			options.translatorId = translator;
			options.maxBytes = cap;
			return options;
		}(), memory) {}
	std::shared_ptr<const TranslationCache::Entry> translate(const Library& library) { return store.translate(library.bytes.data(), library.bytes.size()); }
};

// Captures what the store logs to stderr while `body` runs.
template<class F>
std::string captureStderr(F body, const std::string& scratch) {
	fflush(stderr);
	int saved = dup(2);
	int fd = open(scratch.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
	dup2(fd, 2);
	close(fd);
	body();
	fflush(stderr);
	dup2(saved, 2);
	close(saved);
	auto bytes = readAll(scratch);
	return std::string(bytes.begin(), bytes.end());
}

size_t countOccurrences(const std::string& text, const std::string& what) {
	size_t count = 0;
	for (size_t at = text.find(what); at != std::string::npos; at = text.find(what, at + 1)) {
		++count;
	}
	return count;
}

void testHitAndMiss(const std::string& root) {
	auto dir = freshDirectory(root, "hit");
	std::string expected;
	{
		Instance first(dir);
		auto a = first.translate(libraries[0]);
		report(a != nullptr && first.store.stats().translations == 1 && first.store.stats().stored == 1, "the first request translates and stores");
		expected = fingerprint(*a);
		auto again = first.translate(libraries[0]);
		report(again == a && first.store.stats().memoryHits == 1 && first.store.stats().translations == 1, "the second request in the process comes from memory");
		report(recordFiles(dir).size() == 1, "one file holds the library");
	}
	{
		Instance second(dir);
		auto a = second.translate(libraries[0]);
		auto stats = second.store.stats();
		report(a != nullptr && stats.diskHits == 1 && stats.translations == 0 && stats.stored == 0, "a new process reads the file and translates nothing");
		report(a && fingerprint(*a) == expected, "and gets the same module and descriptions");
		report(stats.bytesRead > 0 && stats.savedNanos <= stats.translateNanos + 1000000000ull, "the statistics count the bytes read");
	}
	{
		Instance third(dir);
		auto b = third.translate(libraries[1]);
		report(b != nullptr && third.store.stats().translations == 1 && third.store.stats().diskHits == 0, "another library is a miss");
		report(recordFiles(dir).size() == 2, "and has a file of its own");
	}
	{
		Instance other(dir, "another-translator");
		auto a = other.translate(libraries[0]);
		report(a != nullptr && other.store.stats().translations == 1 && other.store.stats().diskHits == 0, "another translator does not read this translator's file");
		report(recordFiles(dir).size() == 3, "and keeps its own");
	}
	// something that is not AIR is refused every time and leaves nothing behind
	{
		Instance fresh(dir);
		std::vector<uint8_t> garbage(256, 0x5a);
		Library bad { "garbage", garbage };
		std::string log = captureStderr([&] { report(fresh.translate(bad) == nullptr && fresh.translate(bad) == nullptr, "data that is not AIR gives no library"); }, root + "/stderr");
		report(fresh.store.stats().failures == 1 && recordFiles(dir).size() == 3, "a failed translation is not stored, and is tried once by the process");
	}
}

void testStatsLine(const std::string& root) {
	auto dir = freshDirectory(root, "stats");
	{
		Instance first(dir);
		first.translate(libraries[0]);
		first.translate(libraries[0]);
		auto line = first.store.statsLine();
		report(line.find("1 memory hits, 0 disk hits, 1 translated") != std::string::npos && line.find("wrote") != std::string::npos, "the statistics line counts a translation and a memory hit");
	}
	Instance second(dir);
	second.translate(libraries[0]);
	auto line = second.store.statsLine();
	report(line.find("0 memory hits, 1 disk hits, 0 translated") != std::string::npos && line.find("saved") != std::string::npos, "and a disk hit");
	Instance off("");
	report(off.store.statsLine().find("disk cache off") != std::string::npos, "and says when the disk cache is off");
}

void testKey(const Library& library) {
	const auto& bytes = library.bytes;
	auto base = TranslationStore::keyFor("t", bytes.data(), bytes.size());
	report(TranslationStore::keyFor("t", bytes.data(), bytes.size()) == base, "a key is the same every time");
	report(TranslationStore::keyFor("u", bytes.data(), bytes.size()) != base, "the translator is in the key");
	report(TranslationStore::keyFor("", bytes.data(), bytes.size()) != base, "even when it is empty");
	auto changed = bytes;
	changed[changed.size() / 2] ^= 1;
	report(TranslationStore::keyFor("t", changed.data(), changed.size()) != base, "one changed byte of AIR is in the key");
	changed = bytes;
	changed.push_back(0);
	report(TranslationStore::keyFor("t", changed.data(), changed.size()) != base, "one more byte of AIR is in the key");
	report(TranslationStore::keyFor("t", bytes.data(), bytes.size() - 1) != base, "one byte less is in the key");
	// the length and the id cannot trade bytes
	auto split1 = TranslationStore::keyFor("ab", "c", 1), split2 = TranslationStore::keyFor("a", "bc", 2);
	report(split1 != split2, "the translator and the AIR do not run into each other");
	// libiridium's id, the record encoder's id and the host's word size and byte order
	auto builtIn = TranslationStore::builtInTranslatorId();
	auto plus = builtIn.find('+');
	report(plus != std::string::npos && builtIn.find("-llvm") != std::string::npos && builtIn.find("-llvm") < plus && builtIn.find_first_of("0123456789", builtIn.find("-llvm") + 5) == builtIn.find("-llvm") + 5 && builtIn.find("-llvmunloaded") == std::string::npos && builtIn.find_first_not_of("0123456789abcdef") == 64 &&
		builtIn.find_first_not_of("0123456789abcdef", plus + 1) == plus + 65 && (builtIn.substr(plus + 65) == "-64le" || builtIn.substr(plus + 65) == "-32le" || builtIn.substr(plus + 65) == "-64be" || builtIn.substr(plus + 65) == "-32be"),
		"the built-in translator id has libiridium's id and LLVM version, the record encoder's id, and the host's word size and byte order");
	report(Iridium::translatorId() == builtIn.substr(0, plus), "and libiridium is where the first part comes from");
}

void testCorruption(const std::string& root) {
	struct Damage {
		const char* name;
		void (*apply)(const std::string& path, const std::string& other);
		bool counted;  // is the file read and refused (a link is not followed, so it is not)
	};
	static const Damage damages[] = {
		{ "truncated", [](const std::string& path, const std::string&) { auto bytes = readAll(path); bytes.resize(bytes.size() / 2); writeAll(path, bytes); }, true },
		{ "a flipped bit in the middle", [](const std::string& path, const std::string&) { auto bytes = readAll(path); bytes[bytes.size() / 2] ^= 1; writeAll(path, bytes); }, true },
		{ "a flipped bit in the header", [](const std::string& path, const std::string&) { auto bytes = readAll(path); bytes[20] ^= 1; writeAll(path, bytes); }, true },
		{ "empty", [](const std::string& path, const std::string&) { writeAll(path, {}); }, true },
		{ "garbage", [](const std::string& path, const std::string&) { writeAll(path, std::vector<uint8_t>(500, 0x42)); }, true },
		{ "writable by the group", [](const std::string& path, const std::string&) { chmod(path.c_str(), 0660); }, true },
		{ "another library's file", [](const std::string& path, const std::string& other) { writeAll(path, readAll(other)); }, true },
		{ "a link", [](const std::string& path, const std::string& other) { unlink(path.c_str()); if (symlink(other.c_str(), path.c_str()) != 0) {} }, false },
	};

	for (const auto& damage: damages) {
		auto dir = freshDirectory(root, "corrupt");
		std::string expected, path, otherPath;
		{
			Instance fill(dir);
			expected = fingerprint(*fill.translate(libraries[0]));
			fill.translate(libraries[1]);
			path = fill.store.pathFor(TranslationStore::keyFor("test-translator", libraries[0].bytes.data(), libraries[0].bytes.size()));
			otherPath = fill.store.pathFor(TranslationStore::keyFor("test-translator", libraries[1].bytes.data(), libraries[1].bytes.size()));
		}
		damage.apply(path, otherPath);
		std::string name = damage.name;
		{
			Instance again(dir);
			auto entry = again.translate(libraries[0]);
			auto stats = again.store.stats();
			report(entry && fingerprint(*entry) == expected, name + ": the library is translated again, to the same module");
			report(stats.diskHits == 0 && stats.translations == 1, name + ": nothing was taken from the damaged file");
			report(stats.rejected == (damage.counted ? 1u : 0u), name + ": the file was " + (damage.counted ? "dropped" : "not followed"));
		}
		{
			Instance after(dir);
			auto entry = after.translate(libraries[0]);
			report(entry && after.store.stats().diskHits == 1 && fingerprint(*entry) == expected, name + ": and the file is valid afterwards");
		}
		report(!hasTemporaryFiles(dir), name + ": no temporary file is left");
	}
}

void testSwitches(const std::string& root) {
	auto dir = freshDirectory(root, "switch");
	{
		Instance off("");
		size_t filesBefore = recordFiles(root).size();
		auto a = off.translate(libraries[0]);
		report(a != nullptr && !off.store.persistent() && off.store.stats().translations == 1 && recordFiles(root).size() == filesBefore, "without a directory the library is translated and nothing is written");
		off.translate(libraries[0]);
		report(off.store.stats().memoryHits == 1, "the memory cache still serves repeats");
	}
	{
		Instance zero(dir, "t", 0);
		report(!zero.store.persistent() && zero.translate(libraries[0]) != nullptr && recordFiles(dir).empty() && !exists(dir), "a cap of zero turns the disk store off");
	}

	const char* names[] = { "INDIUM_PIPELINE_CACHE_DIR", "INDIUM_TRANSLATION_CACHE_DIR", "INDIUM_TRANSLATION_CACHE_MAX_MB", "INDIUM_CACHE_STATS", "XDG_CACHE_HOME", "HOME" };
	std::vector<std::pair<std::string, std::string>> saved;
	for (auto name: names) {
		saved.emplace_back(name, getenv(name) ? getenv(name) : "\x01");
		unsetenv(name);
	}
	auto directoryFor = [&](std::initializer_list<std::pair<const char*, const char*>> env) {
		for (auto name: names) {
			unsetenv(name);
		}
		for (const auto& [name, value]: env) {
			setenv(name, value, 1);
		}
		return TranslationStore::defaultOptions();
	};

	report(directoryFor({ { "INDIUM_PIPELINE_CACHE_DIR", "off" } }).directory.empty(), "INDIUM_PIPELINE_CACHE_DIR=off turns the store off");
	report(directoryFor({ { "INDIUM_PIPELINE_CACHE_DIR", "" } }).directory.empty(), "so does an empty value");
	report(directoryFor({ { "INDIUM_PIPELINE_CACHE_DIR", "off" }, { "INDIUM_TRANSLATION_CACHE_DIR", "/x/y" } }).directory.empty(), "and it wins over a directory for the store");
	report(directoryFor({ { "INDIUM_TRANSLATION_CACHE_DIR", "off" }, { "HOME", "/h" } }).directory.empty(), "INDIUM_TRANSLATION_CACHE_DIR=off turns the store off alone");
	report(directoryFor({ { "INDIUM_TRANSLATION_CACHE_DIR", "/x/y" } }).directory == "/x/y", "INDIUM_TRANSLATION_CACHE_DIR names the directory");
	report(directoryFor({ { "INDIUM_PIPELINE_CACHE_DIR", "/p" } }).directory == "/p/translations", "the directory of the pipeline cache holds a translations directory");
	report(directoryFor({ { "XDG_CACHE_HOME", "/xdg" }, { "HOME", "/h" } }).directory == "/xdg/org.darlinghq.indium/translations", "else XDG_CACHE_HOME");
	report(directoryFor({ { "HOME", "/h" } }).directory == "/h/.cache/org.darlinghq.indium/translations", "else ~/.cache");
	report(directoryFor({}).directory.empty(), "with no home there is no directory");
	report(directoryFor({ { "HOME", "/h" } }).maxBytes == TranslationStore::defaultMaxBytes, "the default cap is 512 MiB");
	report(directoryFor({ { "HOME", "/h" }, { "INDIUM_TRANSLATION_CACHE_MAX_MB", "7" } }).maxBytes == 7u << 20, "the cap can be set in MiB");
	report(directoryFor({ { "HOME", "/h" }, { "INDIUM_TRANSLATION_CACHE_MAX_MB", "0" } }).maxBytes == 0, "a cap of 0 is kept");
	std::string log = captureStderr([&] { report(directoryFor({ { "HOME", "/h" }, { "INDIUM_TRANSLATION_CACHE_MAX_MB", "lots" } }).maxBytes == TranslationStore::defaultMaxBytes, "a cap that is not a number is the default"); }, root + "/stderr");
	report(countOccurrences(log, "INDIUM_TRANSLATION_CACHE_MAX_MB") == 1, "and is reported once");
	report(!directoryFor({ { "HOME", "/h" } }).logStats && directoryFor({ { "HOME", "/h" }, { "INDIUM_CACHE_STATS", "1" } }).logStats && !directoryFor({ { "HOME", "/h" }, { "INDIUM_CACHE_STATS", "0" } }).logStats, "INDIUM_CACHE_STATS=1 asks for statistics");

	for (const auto& [name, value]: saved) {
		if (value == "\x01") {
			unsetenv(name.c_str());
		} else {
			setenv(name.c_str(), value.c_str(), 1);
		}
	}
}

void testUnusableDirectory(const std::string& root) {
	if (geteuid() == 0) {
		std::printf("SKIP unusable directories (running as root)\n");
		return;
	}
	auto base = freshDirectory(root, "unusable");
	mkdir(base.c_str(), 0700);

	// a parent that cannot be written to
	auto readOnly = base + "/readonly";
	mkdir(readOnly.c_str(), 0500);
	std::string log = captureStderr([&] {
		Instance store(readOnly + "/cache/translations");
		report(!store.store.persistent(), "a directory that cannot be made turns the disk store off");
		report(store.translate(libraries[0]) != nullptr && store.translate(libraries[1]) != nullptr, "and libraries are still translated");
	}, root + "/stderr");
	report(countOccurrences(log, "not cached on disk") == 1, "with one line in the log");

	// a directory others can write to
	auto open = base + "/open";
	mkdir(open.c_str(), 0700);
	chmod(open.c_str(), 0777);
	log = captureStderr([&] {
		Instance store(open);
		report(!store.store.persistent() && store.translate(libraries[0]) != nullptr && recordFiles(open).empty(), "a directory others can write to is not used");
	}, root + "/stderr");
	report(countOccurrences(log, "not cached on disk") == 1, "with one line in the log");

	// the directory turns read-only after the store was made: nothing more is written, files are still read
	auto late = base + "/late";
	Instance seed(late);
	seed.translate(libraries[0]);
	auto records = recordFiles(late);
	std::string versionDirectory = records[0].substr(0, records[0].rfind('/'));
	chmod(versionDirectory.c_str(), 0500);
	log = captureStderr([&] {
		Instance store(late);
		report(store.translate(libraries[0]) != nullptr && store.store.stats().diskHits == 1, "files of a read-only directory are still read");
		report(store.translate(libraries[1]) != nullptr && store.translate(libraries[2]) != nullptr, "and other libraries are translated");
		report(store.store.stats().stored == 0, "without writing");
	}, root + "/stderr");
	report(countOccurrences(log, "not cached on disk") == 1, "with one line in the log, not one per library");
	chmod(versionDirectory.c_str(), 0700);
	removeTree(base);
}

void testEviction(const std::string& root) {
	auto dir = freshDirectory(root, "evict");
	size_t count = std::min<size_t>(libraries.size(), 6);

	// the size of each library's file, from an unlimited store
	std::vector<uint64_t> sizes;
	{
		Instance measure(dir);
		for (size_t i = 0; i < count; ++i) {
			measure.translate(libraries[i]);
		}
		for (size_t i = 0; i < count; ++i) {
			struct stat info;
			auto path = measure.store.pathFor(TranslationStore::keyFor("test-translator", libraries[i].bytes.data(), libraries[i].bytes.size()));
			sizes.push_back(stat(path.c_str(), &info) == 0 ? info.st_size : 0);
		}
	}
	uint64_t all = 0, largest = 0;
	for (auto size: sizes) {
		all += size;
		largest = std::max(largest, size);
	}
	report(recordFiles(dir).size() == count && !sizes.empty() && std::count(sizes.begin(), sizes.end(), 0) == 0, "the libraries have a file each");

	// A cap that holds about half of them. The files are dated hour by hour, the first the oldest; then the
	// first is used again, which makes it the newest, and a store of another translator writes a file, which
	// makes it scan the directory and make room.
	uint64_t cap = all / 2 + largest / 4;
	time_t now = time(nullptr);
	for (size_t i = 0; i < count; ++i) {
		Instance probe(dir);
		auto path = probe.store.pathFor(TranslationStore::keyFor("test-translator", libraries[i].bytes.data(), libraries[i].bytes.size()));
		struct timeval times[2] = { { now - 3600 * long(count - i), 0 }, { now - 3600 * long(count - i), 0 } };
		utimes(path.c_str(), times);
	}
	{
		Instance used(dir, "test-translator", cap);
		used.translate(libraries[0]);
		report(used.store.stats().diskHits == 1, "the oldest library is used again");
	}
	{
		Instance newer(dir, "newer-translator", cap);
		newer.translate(libraries[count - 1]);
		report(newer.store.stats().stored == 1 && newer.store.stats().evicted > 0, "a write that goes past the cap deletes files");
	}
	report(totalSize(dir) <= cap, "the files stay under the cap");
	{
		Instance check(dir, "test-translator", cap);
		check.translate(libraries[0]);
		report(check.store.stats().diskHits == 1, "the file that was used last is still there");
		check.translate(libraries[1]);
		report(check.store.stats().diskHits == 1 && check.store.stats().translations == 1, "and the oldest one that was not used was deleted");
	}
	report(!hasTemporaryFiles(dir), "no temporary file is left");

	// a record bigger than the cap is not kept
	auto tiny = freshDirectory(root, "tiny");
	{
		Instance store(tiny, "test-translator", 100);
		report(store.translate(libraries[0]) != nullptr && recordFiles(tiny).empty() && store.store.stats().stored == 0, "a record bigger than the cap is not written");
	}
	removeTree(dir);
	removeTree(tiny);
}

void testThreads(const std::string& root) {
	auto dir = freshDirectory(root, "threads");
	Instance shared(dir);
	std::vector<std::string> expected;
	for (const auto& library: libraries) {
		Instance reference("");
		expected.push_back(fingerprint(*reference.translate(library)));
	}
	std::atomic<unsigned> wrong { 0 };
	std::vector<std::thread> threads;
	for (int t = 0; t < 8; ++t) {
		threads.emplace_back([&, t] {
			for (size_t round = 0; round < libraries.size() * 2; ++round) {
				size_t index = (t + round) % libraries.size();
				auto entry = shared.translate(libraries[index]);
				if (!entry || fingerprint(*entry) != expected[index]) {
					++wrong;
				}
			}
		});
	}
	for (auto& thread : threads) {
		thread.join();
	}
	report(wrong == 0, "eight threads get the same modules");
	report(shared.store.stats().translations == libraries.size(), "and each library was translated once, not once per thread");
	report(recordFiles(dir).size() == libraries.size() && !hasTemporaryFiles(dir), "and leave one file per library and no temporary file");
	Instance again(dir);
	bool all = true;
	for (size_t i = 0; i < libraries.size(); ++i) {
		auto entry = again.translate(libraries[i]);
		all = all && entry && fingerprint(*entry) == expected[i];
	}
	report(all && again.store.stats().diskHits == libraries.size() && again.store.stats().translations == 0, "the files they left are all valid");
	removeTree(dir);
}

// Without a disk store the threads still share the in-memory cache, and still translate a library once.
void testThreadsWithoutDisk() {
	Instance shared("");
	std::vector<std::thread> threads;
	for (int t = 0; t < 8; ++t) {
		threads.emplace_back([&] { shared.translate(libraries[0]); });
	}
	for (auto& thread: threads) {
		thread.join();
	}
	report(shared.store.stats().translations == 1, "eight threads asking for one library without a disk store translate it once");
}

// Waiters on a library that cannot be translated do not each try it again.
void testFailureIsRemembered(const std::string& root) {
	auto dir = freshDirectory(root, "failure");
	Instance shared(dir);
	Library bad { "garbage", std::vector<uint8_t>(4096, 0x5a) };
	std::atomic<unsigned> translated { 0 };
	std::vector<std::thread> threads;
	std::string log = captureStderr([&] {
		for (int t = 0; t < 8; ++t) {
			threads.emplace_back([&] { translated += shared.translate(bad) != nullptr; });
		}
		for (auto& thread: threads) {
			thread.join();
		}
	}, root + "/stderr");
	report(translated == 0 && shared.store.stats().failures == 1, "eight threads asking for a library that cannot be translated try it once");
	report(countOccurrences(log, "translation failed") <= 1, "and Iridium reports it once");
	report(recordFiles(dir).empty(), "and nothing is written");
	std::string first, second;
	Instance reasons(dir);
	reasons.store.translate(bad.bytes.data(), bad.bytes.size(), &first);
	reasons.store.translate(bad.bytes.data(), bad.bytes.size(), &second);
	report(!first.empty() && first == second && reasons.store.stats().failures == 1, "the reason comes with the failure and with every later request");
	Instance another(dir);
	report(another.translate(bad) == nullptr && another.store.stats().failures == 1, "another process tries again: failures are not on disk");
}

// A lock file that is held is not deleted by the scan that removes stale ones; one that is not held is.
void testStaleLockFiles(const std::string& root) {
	auto dir = freshDirectory(root, "locks");
	Instance first(dir);
	first.translate(libraries[0]);
	auto key = TranslationStore::keyFor("test-translator", libraries[0].bytes.data(), libraries[0].bytes.size());
	auto lockPath = first.store.pathFor(key) + ".lock";
	report(exists(lockPath), "translating a library leaves its lock file");

	// two hours old, so that the scan counts it stale
	time_t old = time(nullptr) - 7200;
	struct timeval times[2] = { { old, 0 }, { old, 0 } };
	int fd = open(lockPath.c_str(), O_RDWR);
	flock(fd, LOCK_EX);
	utimes(lockPath.c_str(), times);
	{
		// the first write of a process scans the directory
		Instance scanner(dir, "another-translator");
		scanner.translate(libraries[1]);
	}
	report(exists(lockPath), "the scan does not delete a lock file somebody holds");
	flock(fd, LOCK_UN);
	close(fd);
	{
		Instance scanner(dir, "a-third-translator");
		scanner.translate(libraries[1]);
	}
	report(!exists(lockPath), "and deletes it once nobody holds it");
}

// Translations that really run at the same time: every thread has a store of its own with nothing cached,
// so each request goes to Iridium.
void testParallelTranslation() {
	std::vector<std::string> expected;
	for (const auto& library: libraries) {
		Instance reference("");
		expected.push_back(fingerprint(*reference.translate(library)));
	}
	std::atomic<unsigned> wrong { 0 };
	std::vector<std::thread> threads;
	for (int t = 0; t < 8; ++t) {
		threads.emplace_back([&, t] {
			for (int round = 0; round < 6; ++round) {
				for (size_t i = 0; i < libraries.size(); ++i) {
					size_t index = (i + t) % libraries.size();
					Instance own("");
					auto entry = own.translate(libraries[index]);
					if (!entry || fingerprint(*entry) != expected[index]) {
						++wrong;
					}
				}
			}
		});
	}
	for (auto& thread: threads) {
		thread.join();
	}
	report(wrong == 0, "eight threads translating at the same time get the right modules");
}

// The store of the process (what newLibrary uses) keys on the built-in translator id: a file another id made
// is not read, and its own file is named by the built-in id.
void testSharedStore(const std::string& root) {
	auto dir = freshDirectory(root, "shared");
	unsetenv("INDIUM_PIPELINE_CACHE_DIR");
	setenv("INDIUM_TRANSLATION_CACHE_DIR", dir.c_str(), 1);
	{
		Instance foreign(dir, "another-translator");
		foreign.translate(libraries[0]);
	}
	auto& shared = TranslationStore::shared();
	auto entry = shared.translate(libraries[0].bytes.data(), libraries[0].bytes.size());
	report(entry != nullptr && shared.stats().translations == 1 && shared.stats().diskHits == 0, "the store of the process does not read a file made under another translator id");
	Instance builtIn(dir, TranslationStore::builtInTranslatorId());
	auto path = builtIn.store.pathFor(TranslationStore::keyFor(TranslationStore::builtInTranslatorId(), libraries[0].bytes.data(), libraries[0].bytes.size()));
	report(exists(path), "and writes under the built-in translator id");
	unsetenv("INDIUM_TRANSLATION_CACHE_DIR");
	removeTree(dir);
}

int runChild(const std::string& dir, uint64_t cap, size_t rounds) {
	Sha256 all;
	uint64_t translations = 0;
	for (size_t round = 0; round < rounds; ++round) {
		Instance instance(dir, "test-translator", cap);
		for (size_t i = 0; i < libraries.size(); ++i) {
			auto entry = instance.translate(libraries[(i + round) % libraries.size()]);
			if (!entry) {
				return 2;
			}
			if (round == 0) {
				auto print = fingerprint(*entry);
				all.update(print.data(), print.size());
			}
		}
		translations += instance.store.stats().translations;
	}
	std::printf("%s %llu\n", hexOf(all.finish()).c_str(), (unsigned long long)translations);
	return 0;
}

void testProcesses(const std::string& self, const std::string& root, const std::vector<std::string>& paths, uint64_t cap, const char* name) {
	auto dir = freshDirectory(root, name);
	// the answer of one process, in the order the children use: round 0 starts at library 0
	std::vector<std::string> prints;
	{
		Instance reference("");
		Sha256 all;
		for (const auto& library: libraries) {
			auto print = fingerprint(*reference.translate(library));
			all.update(print.data(), print.size());
		}
		prints.push_back(hexOf(all.finish()));
	}

	std::vector<pid_t> children;
	std::vector<std::string> outputs;
	for (int i = 0; i < 6; ++i) {
		std::string output = root + "/child-" + std::to_string(i);
		outputs.push_back(output);
		std::vector<std::string> args { self, "child", dir, std::to_string(cap), "3" };
		for (const auto& path: paths) {
			args.push_back(path);
		}
		std::vector<char*> argv;
		for (auto& arg: args) {
			argv.push_back(arg.data());
		}
		argv.push_back(nullptr);
		posix_spawn_file_actions_t actions;
		posix_spawn_file_actions_init(&actions);
		posix_spawn_file_actions_addopen(&actions, 1, output.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
		pid_t pid = 0;
		if (posix_spawn(&pid, self.c_str(), &actions, nullptr, argv.data(), environ) == 0) {
			children.push_back(pid);
		}
		posix_spawn_file_actions_destroy(&actions);
	}
	bool allOk = children.size() == 6;
	bool same = true;
	uint64_t translations = 0;
	for (size_t i = 0; i < children.size(); ++i) {
		int status = 0;
		waitpid(children[i], &status, 0);
		allOk = allOk && WIFEXITED(status) && WEXITSTATUS(status) == 0;
		auto text = readAll(outputs[i]);
		std::string line(text.begin(), text.end());
		auto space = line.find(' ');
		same = same && line.substr(0, space) == prints[0];
		if (space != std::string::npos) {
			translations += std::strtoull(line.c_str() + space + 1, nullptr, 10);
		}
		unlink(outputs[i].c_str());
	}
	report(allOk, std::string("six processes using one directory all finish (") + name + ")");
	report(same, "and get the same modules as one process alone");
	if (cap == TranslationStore::defaultMaxBytes) {
		report(translations == libraries.size(), "and the library each of them needed first was translated once in all, not once per process");
	}
	report(!hasTemporaryFiles(dir), "and leave no temporary file");

	// every file left is valid for its key: a store over the directory reads or drops each, never fails
	Instance check(dir, "test-translator", cap);
	bool valid = true;
	for (const auto& library: libraries) {
		valid = valid && check.translate(library) != nullptr;
	}
	report(valid && check.store.stats().diskHits + check.store.stats().translations == libraries.size(), "every library is still served");
	if (cap != TranslationStore::defaultMaxBytes) {
		report(totalSize(dir) <= cap + cap / 8 + 200000, "the files stay about the cap");
	}
	removeTree(dir);
}

}

int main(int argc, char** argv) {
	bool child = argc >= 6 && std::strcmp(argv[1], "child") == 0;
	int firstLibrary = child ? 5 : 2;
	if (argc <= firstLibrary) {
		std::printf("usage: %s <scratch directory> <library>...\n", argv[0]);
		return 2;
	}
	if (!Iridium::init()) {
		std::printf("no libLLVM\n");
		return 77;
	}
	std::vector<std::string> paths;
	for (int i = firstLibrary; i < argc; ++i) {
		paths.push_back(argv[i]);
		libraries.push_back({ argv[i], readAll(argv[i]) });
		if (libraries.back().bytes.empty()) {
			std::printf("cannot read %s\n", argv[i]);
			return 2;
		}
	}
	if (child) {
		return runChild(argv[2], std::strtoull(argv[3], nullptr, 10), std::strtoull(argv[4], nullptr, 10));
	}

	std::string root = argv[1];
	removeTree(root);
	system(("mkdir -p '" + root + "'").c_str());
	chmod(root.c_str(), 0700);

	testKey(libraries[0]);
	testStatsLine(root);
	testHitAndMiss(root);
	testCorruption(root);
	testSwitches(root);
	testUnusableDirectory(root);
	testEviction(root);
	testThreads(root);
	testThreadsWithoutDisk();
	testFailureIsRemembered(root);
	testStaleLockFiles(root);
	testParallelTranslation();
	testProcesses(argv[0], root, paths, TranslationStore::defaultMaxBytes, "no cap in play");
	testProcesses(argv[0], root, paths, 40000, "a small cap");
	testSharedStore(root);

	removeTree(root);
	Iridium::finit();
	std::printf("%u failure(s)\n", failures);
	return failures ? 1 : 0;
}
