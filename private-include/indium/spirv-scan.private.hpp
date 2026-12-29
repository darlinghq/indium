#pragma once

#include <vulkan/vulkan.h>

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace Indium {
	/**
	 * Reads the literal string operand that starts at word `first` of an instruction that ends at `limit`, into `text`;
	 * `end` is the word after the one that holds its terminator. Returns false (and sets `end` to `limit`) when no word
	 * of the operand has one; `text` is what was read.
	 */
	bool readSpirvLiteralString(const std::vector<uint32_t>& words, size_t first, size_t limit, std::string& text, size_t& end);

	/** An OpTypeImage, as an entry point's variable declares it. */
	struct SpirvImageType {
		/** `float`, `half`, `int` or `uint` (as MSL writes them); empty for any other sampled type. */
		std::string sampledType;
		uint32_t dim = 0;
		/** 0 not a depth image, 1 depth, 2 unknown (what mslc writes for a sampled color texture). */
		uint32_t depth = 0;
		bool arrayed = false;
		bool multisampled = false;
		/** The Sampled operand: 0 known only at run time, 1 sampled (a texture), 2 storage. Not part of ==. */
		uint32_t sampled = 0;
		uint32_t format = 0;

		bool operator==(const SpirvImageType& other) const {
			return sampledType == other.sampledType && dim == other.dim && depth == other.depth &&
				arrayed == other.arrayed && multisampled == other.multisampled && format == other.format;
		}
	};

	struct SpirvEntryPoint {
		VkSubgroupFeatureFlags subgroupOperations = 0;
		bool usesExplicitInterpolation = false;
		/** The type of each input variable of the interface that has a Location (`float4`, `uint2`, ...), by Location. */
		std::unordered_map<uint32_t, std::string> inputTypes;
		/**
		 * The image type of each variable with a Binding that the interface lists, by Binding, whether the variable is of
		 * an image type or of a sampled image type. From SPIR-V 1.4 an entry point lists every global variable it uses;
		 * an older module lists only its inputs and outputs, so nothing is found for it. A binding that two variables
		 * of the interface declare with different image types is left out.
		 */
		std::unordered_map<uint32_t, SpirvImageType> images;
	};

	/** What Indium reads from a SPIR-V module outside the translation: the image and input types of its entry points. */
	struct SpirvScan {
		uint32_t version = 0;
		bool usesSubgroupExtendedTypes = false;
		/** The capabilities the module declares (OpCapability). */
		std::set<uint32_t> capabilities;
		/** By execution model and name. */
		std::map<std::pair<uint32_t, std::string>, SpirvEntryPoint> entryPoints;
		/** The image type of every variable of the module with a Binding, by Binding; one declared with several types is left out. */
		std::unordered_map<uint32_t, SpirvImageType> moduleImages;
	};

	/**
	 * Scans a module. The module does not have to be valid, but it has to be shaped like one: nullopt for a size that is
	 * not a whole number of words or has no room for the header, a wrong magic number, an instruction of no words or
	 * that runs past the end of the module, an entry point with no operands for its name or whose name has no
	 * terminator.
	 */
	std::optional<SpirvScan> scanSpirv(const void* data, size_t length);
}
