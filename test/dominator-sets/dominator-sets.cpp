// Copyright (C) 2026 Darling Developers
//
// The structurizer finds the merge and continue blocks of a function from its dominator and post-dominator sets
// (solveBlockSets in air.cpp). The sets were once std::set<LLVMBasicBlockRef> and are now bitsets, which the large
// shaders of real applications needed to translate in reasonable time. The old algorithm is kept here, over block
// numbers, as the oracle: both must give the same set for every block of every graph, including graphs with
// irreducible loops, unreachable blocks, blocks that cannot reach an exit, a universe that is only part of the
// function and neighbours outside it. A timing check on a large graph shows what the bitsets are for.

#include "../../src/iridium/air.cpp"
#include <chrono>
#include <cstdio>
#include <map>
#include <random>

namespace {

unsigned failures = 0;

void report(bool ok, const char* what) {
	std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
	failures += !ok;
}

using Graph = std::vector<std::vector<size_t>>;
using OracleSet = std::set<size_t>;

// the algorithm as it was before the bitsets, with block numbers in place of block pointers
std::map<size_t, OracleSet> oracleSolve(size_t blockCount, const std::set<size_t>& universe, const Graph& neighbours, const std::vector<bool>& isRoot) {
	std::map<size_t, OracleSet> sets;
	for (auto block: universe) {
		sets[block] = isRoot[block] ? OracleSet { block } : universe;
	}
	for (bool changed = true; changed;) {
		changed = false;
		for (size_t block = 0; block < blockCount; ++block) {
			if (!universe.count(block) || isRoot[block]) {
				continue;
			}
			auto next = universe;
			for (auto neighbour: neighbours[block]) {
				OracleSet result;
				std::set_intersection(next.begin(), next.end(), sets[neighbour].begin(), sets[neighbour].end(), std::inserter(result, result.begin()));
				next = std::move(result);
			}
			next.insert(block);
			if (next != sets[block]) {
				sets[block] = std::move(next);
				changed = true;
			}
		}
	}
	return sets;
}

BlockSet toBlockSet(size_t blockCount, const std::set<size_t>& members) {
	BlockSet set(blockCount);
	for (auto member: members) {
		set.insert(member);
	}
	return set;
}

// whether both implementations give every block the same set
bool sameSets(size_t blockCount, const std::set<size_t>& universe, const Graph& neighbours, const std::vector<bool>& isRoot) {
	auto expected = oracleSolve(blockCount, universe, neighbours, isRoot);
	auto actual = solveBlockSets(blockCount, toBlockSet(blockCount, universe), neighbours, isRoot);
	for (size_t block = 0; block < blockCount; ++block) {
		auto found = expected.find(block);
		if (actual[block] != toBlockSet(blockCount, found == expected.end() ? std::set<size_t> {} : found->second)) {
			return false;
		}
	}
	return true;
}

std::set<size_t> everyBlock(size_t blockCount) {
	std::set<size_t> all;
	for (size_t i = 0; i < blockCount; ++i) {
		all.insert(i);
	}
	return all;
}

// the predecessors of each block of a graph given by its successors
Graph reversed(const Graph& successors) {
	Graph predecessors(successors.size());
	for (size_t block = 0; block < successors.size(); ++block) {
		for (auto successor: successors[block]) {
			predecessors[successor].push_back(block);
		}
	}
	return predecessors;
}

// dominators over the predecessors, rooted at block 0, and post-dominators over the successors, rooted at the blocks
// without any
bool sameDominatorsAndPostDominators(const Graph& successors) {
	size_t blockCount = successors.size();
	std::vector<bool> entry(blockCount, false);
	entry[0] = true;
	std::vector<bool> exit(blockCount, false);
	for (size_t block = 0; block < blockCount; ++block) {
		exit[block] = successors[block].empty();
	}
	auto all = everyBlock(blockCount);
	return sameSets(blockCount, all, reversed(successors), entry) && sameSets(blockCount, all, successors, exit);
}

struct Case {
	const char* what;
	Graph successors;
};

// a chain of `count` diamonds, each ending where the next one starts: 3 blocks per diamond plus a final exit, the way
// structured shader code looks. Every `loopEvery`th diamond also loops back to its first block.
Graph diamonds(size_t count, size_t loopEvery) {
	Graph graph(count * 3 + 1);
	for (size_t i = 0; i < count; ++i) {
		size_t head = i * 3;
		graph[head] = { head + 1, head + 2 };
		graph[head + 1] = { head + 3 };
		graph[head + 2] = { head + 3 };
		if (loopEvery && i % loopEvery == loopEvery - 1) {
			graph[head + 2].push_back(head);
		}
	}
	return graph;
}

}

int main() {
	std::vector<Case> cases {
		{ "one block", { {} } },
		{ "a chain", { { 1 }, { 2 }, { 3 }, {} } },
		{ "a diamond", { { 1, 2 }, { 3 }, { 3 }, {} } },
		{ "a diamond inside a diamond", { { 1, 6 }, { 2, 3 }, { 4 }, { 4 }, { 5 }, { 7 }, { 7 }, {} } },
		{ "a loop with a break out of its middle", { { 1 }, { 2, 5 }, { 3, 4 }, { 1 }, { 5 }, {} } },
		{ "a loop that is its own header and latch", { { 1 }, { 1, 2 }, {} } },
		{ "two nested loops", { { 1 }, { 2 }, { 3, 2 }, { 4, 1 }, {} } },
		{ "an irreducible loop with two entries", { { 1, 2 }, { 2, 3 }, { 1, 3 }, {} } },
		{ "an irreducible loop reached from a later block", { { 3 }, { 2 }, { 1, 4 }, { 1, 2 }, {} } },
		{ "a block no path reaches", { { 2 }, { 2 }, {} } },
		{ "an unreachable block that branches into a loop", { { 2 }, { 2 }, { 3, 4 }, { 2 }, {} } },
		{ "a loop with no way out", { { 1 }, { 2 }, { 1 } } },
		{ "a loop with no way out beside a path that exits", { { 1, 3 }, { 2 }, { 1 }, {} } },
		{ "several exits", { { 1, 2 }, { 3, 4 }, { 4 }, {}, {} } },
		{ "a successor listed twice", { { 1, 1 }, {} } },
	};

	for (const auto& c: cases) {
		report(sameDominatorsAndPostDominators(c.successors), (std::string("the same dominators and post-dominators for ") + c.what).c_str());
	}

	// the sets of a loop body: only its blocks are solved, and the latch is the only root. A neighbour outside the
	// body has the empty set (the translator never gives one, but the result must not depend on that)
	{
		Graph successors { { 1 }, { 2, 5 }, { 3, 4 }, { 1 }, { 5 }, {} };
		std::vector<bool> latchIsRoot { false, false, false, true, false, false };
		bool ok = sameSets(6, { 1, 2, 3, 4 }, successors, latchIsRoot);
		report(ok, "the same sets over part of a function with neighbours outside it");
	}

	// block counts around the words of the bitset, with a random graph of each shape
	{
		std::mt19937 random(2026);
		bool ok = true;
		for (size_t blockCount: { 1, 2, 3, 7, 31, 32, 33, 63, 64, 65, 100, 127, 128, 129, 192, 193, 250 }) {
			for (unsigned round = 0; round < 12; ++round) {
				Graph successors(blockCount);
				for (size_t block = 0; block < blockCount; ++block) {
					unsigned degree = random() % 4;
					for (unsigned k = 0; k < degree; ++k) {
						successors[block].push_back(random() % blockCount);
					}
				}
				ok = sameDominatorsAndPostDominators(successors) && ok;

				// and a random part of it as the universe
				std::set<size_t> part;
				std::vector<bool> isRoot(blockCount, false);
				for (size_t block = 0; block < blockCount; ++block) {
					if (random() % 3) {
						part.insert(block);
					}
					isRoot[block] = random() % 8 == 0;
				}
				ok = sameSets(blockCount, part, successors, isRoot) && ok;
			}
		}
		report(ok, "the same sets for 204 random graphs of 1 to 250 blocks, whole and in part");
	}

	// a large graph: the answers must still match, and the bitsets must be much faster
	{
		auto successors = diamonds(120, 5);
		size_t blockCount = successors.size();
		std::vector<bool> exit(blockCount, false);
		for (size_t block = 0; block < blockCount; ++block) {
			exit[block] = successors[block].empty();
		}
		auto all = everyBlock(blockCount);
		auto allBits = toBlockSet(blockCount, all);

		auto time = [](auto&& fn) {
			auto start = std::chrono::steady_clock::now();
			fn();
			return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
		};
		std::map<size_t, OracleSet> expected;
		std::vector<BlockSet> actual;
		double oracleSeconds = time([&]() { expected = oracleSolve(blockCount, all, successors, exit); });
		double bitsetSeconds = time([&]() { actual = solveBlockSets(blockCount, allBits, successors, exit); });

		bool same = true;
		for (size_t block = 0; block < blockCount; ++block) {
			same = same && actual[block] == toBlockSet(blockCount, expected[block]);
		}
		std::printf("     post-dominators of %zu blocks: std::set %.3f s, bitset %.3f s (%.0fx)\n", blockCount, oracleSeconds, bitsetSeconds, oracleSeconds / bitsetSeconds);
		report(same, "the same post-dominators on a large structured graph");
		// The equivalence checks above are strict. This one only has to tell the cubic algorithm from a fast one: the
		// bitsets are about 2000 times faster here, so three times leaves room for a slow or noisy machine.
		report(bitsetSeconds * 3 < oracleSeconds, "the bitset solver is at least three times faster on it");
	}

	return failures ? 1 : 0;
}
