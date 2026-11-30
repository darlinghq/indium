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

#include <indium/translation-store.private.hpp>
#include <iridium/iridium.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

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
		report(fresh.store.stats().failures == 2 && recordFiles(dir).size() == 3, "a failed translation is not stored");
	}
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
	auto builtIn = TranslationStore::builtInTranslatorId();
	report(builtIn.size() > 64 && builtIn.find_first_not_of("0123456789abcdef") == 64 && (builtIn.substr(64) == "-64le" || builtIn.substr(64) == "-32le" || builtIn.substr(64) == "-64be" || builtIn.substr(64) == "-32be"), "the built-in translator id is a SHA-256 and the host's word size and byte order");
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

}

int main(int argc, char** argv) {
	int firstLibrary = 2;
	if (argc <= firstLibrary) {
		std::printf("usage: %s <scratch directory> <library>...\n", argv[0]);
		return 2;
	}
	if (!Iridium::init()) {
		std::printf("no libLLVM\n");
		return 77;
	}
	for (int i = firstLibrary; i < argc; ++i) {
		libraries.push_back({ argv[i], readAll(argv[i]) });
		if (libraries.back().bytes.empty()) {
			std::printf("cannot read %s\n", argv[i]);
			return 2;
		}
	}

	std::string root = argv[1];
	removeTree(root);
	system(("mkdir -p '" + root + "'").c_str());
	chmod(root.c_str(), 0700);

	testKey(libraries[0]);
	testHitAndMiss(root);
	testCorruption(root);
	testSwitches(root);
	testUnusableDirectory(root);
	testEviction(root);

	removeTree(root);
	Iridium::finit();
	std::printf("%u failure(s)\n", failures);
	return failures ? 1 : 0;
}
