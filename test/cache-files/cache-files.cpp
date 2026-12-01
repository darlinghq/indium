// Copyright (C) 2026 Lubos Dolezel
//
// The helpers the on-disk caches share:
//  - writeFileAtomically: a reader that looks at the file while it is rewritten over and over sees a whole
//    old file or a whole new one, never a part of either (a writer that wrote to the final name would be
//    seen truncated or half done), and leaves no temporary file; a directory that is not there is a failure;
//  - readPrivateFile: a file of another mode, a link, a file too big or too small is not read;
//  - makeDirectories and directoryIsPrivate.

#include <indium/cache-files.private.hpp>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {

unsigned failures = 0;

void report(bool ok, const std::string& what) {
	std::printf("%s %s\n", ok ? "PASS" : "FAIL", what.c_str());
	failures += !ok;
}

size_t countEntries(const std::string& directory) {
	size_t count = 0;
	if (auto dir = opendir(directory.c_str())) {
		while (auto entry = readdir(dir)) {
			count += entry->d_name[0] != '.';
		}
		closedir(dir);
	}
	return count;
}

}

int main(int argc, char** argv) {
	if (argc < 2) {
		return 2;
	}
	std::string root = argv[1];
	if (system(("rm -rf '" + root + "'").c_str()) != 0) {
	}
	report(Indium::CacheFiles::makeDirectories(root + "/a/b"), "makeDirectories makes a path");
	report(Indium::CacheFiles::directoryIsPrivate(root + "/a/b"), "and what it makes is private");
	chmod((root + "/a/b").c_str(), 0777);
	report(!Indium::CacheFiles::directoryIsPrivate(root + "/a/b"), "a directory others can write to is not");
	chmod((root + "/a/b").c_str(), 0700);

	// readers against a writer
	std::string directory = root + "/a/b";
	std::string path = directory + "/file";
	const size_t size = 6 * 1024 * 1024;
	std::vector<uint8_t> one(size, 0x11), two(size, 0x22);
	report(Indium::CacheFiles::writeFileAtomically(path, one.data(), one.size()), "a file is written");

	std::atomic<bool> done { false };
	std::atomic<unsigned long> reads { 0 }, torn { 0 };
	std::vector<std::thread> readers;
	for (int i = 0; i < 3; ++i) {
		readers.emplace_back([&] {
			std::vector<uint8_t> bytes;
			while (!done) {
				if (Indium::CacheFiles::readPrivateFile(path, 0, size * 2, bytes) != Indium::CacheFiles::ReadResult::Ok) {
					++torn;  // the file was there before the first rewrite and is never removed
					continue;
				}
				bool whole = bytes.size() == size && (bytes.front() == 0x11 || bytes.front() == 0x22);
				for (size_t at = 0; whole && at < bytes.size(); at += 4093) {
					whole = bytes[at] == bytes.front();
				}
				whole = whole && bytes.back() == bytes.front();
				torn += !whole;
				++reads;
			}
		});
	}
	bool allWritten = true;
	for (int i = 0; i < 150; ++i) {
		const auto& bytes = i % 2 ? two : one;
		allWritten = allWritten && Indium::CacheFiles::writeFileAtomically(path, bytes.data(), bytes.size());
	}
	done = true;
	for (auto& reader: readers) {
		reader.join();
	}
	report(allWritten, "the file is rewritten 150 times");
	report(reads > 0 && torn == 0, "readers saw only whole files while it was rewritten (" + std::to_string(reads.load()) + " reads)");
	report(countEntries(directory) == 1, "and no temporary file is left");

	report(!Indium::CacheFiles::writeFileAtomically(root + "/missing/file", one.data(), 16), "a directory that is not there is a failure");
	report(countEntries(root) == 1, "which leaves nothing behind");

	// what is not read
	std::vector<uint8_t> bytes;
	using R = Indium::CacheFiles::ReadResult;
	report(Indium::CacheFiles::readPrivateFile(directory + "/none", 0, 100, bytes) == R::Missing, "a file that is not there is missing");
	Indium::CacheFiles::writeFileAtomically(directory + "/small", one.data(), 10);
	report(Indium::CacheFiles::readPrivateFile(directory + "/small", 0, 100, bytes) == R::Ok && bytes.size() == 10, "a file within the limits is read");
	report(Indium::CacheFiles::readPrivateFile(directory + "/small", 11, 100, bytes) == R::Invalid, "one smaller than the minimum is not");
	report(Indium::CacheFiles::readPrivateFile(directory + "/small", 0, 9, bytes) == R::Invalid, "one bigger than the maximum is not");
	chmod((directory + "/small").c_str(), 0660);
	report(Indium::CacheFiles::readPrivateFile(directory + "/small", 0, 100, bytes) == R::Invalid, "one the group can write is not");
	chmod((directory + "/small").c_str(), 0600);
	if (symlink((directory + "/small").c_str(), (directory + "/link").c_str()) != 0) {
	}
	report(Indium::CacheFiles::readPrivateFile(directory + "/link", 0, 100, bytes) == R::Missing, "a link is not followed");

	if (system(("rm -rf '" + root + "'").c_str()) != 0) {
	}
	std::printf("%u failure(s)\n", failures);
	return failures ? 1 : 0;
}
