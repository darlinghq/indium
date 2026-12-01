#pragma once

#include <indium/types.hpp>
#include <indium/types.private.hpp>

namespace Indium {
	/**
	 * The unit a sparse tile of `format` is counted in: one texel, or one block of a block-compressed format.
	 * A sparse tile holds one plane of the image, so a depth-stencil format counts the depth plane and a stencil
	 * view (X32_Stencil8, X24_Stencil8) the stencil plane. `bytes` is 0 for a format with no known size.
	 */
	static constexpr TexelBlock sparseTileBlock(PixelFormat format) {
		auto block = pixelFormatTexelBlock(format);
		if (block.bytes != 0) {
			return block;
		}
		switch (format) {
			case PixelFormat::Stencil8:
			case PixelFormat::X32_Stencil8:
			case PixelFormat::X24_Stencil8:
				return { 1, 1, 1 };
			// PVRTC: 4x4 texels in 8 bytes (4 bits a texel), 8x4 texels in 8 bytes (2 bits a texel)
			case PixelFormat::PVRTC_RGB_4BPP:
			case PixelFormat::PVRTC_RGB_4BPP_sRGB:
			case PixelFormat::PVRTC_RGBA_4BPP:
			case PixelFormat::PVRTC_RGBA_4BPP_sRGB:
				return { 4, 4, 8 };
			case PixelFormat::PVRTC_RGB_2BPP:
			case PixelFormat::PVRTC_RGB_2BPP_sRGB:
			case PixelFormat::PVRTC_RGBA_2BPP:
			case PixelFormat::PVRTC_RGBA_2BPP_sRGB:
				return { 8, 4, 8 };
			case PixelFormat::Depth16Unorm:
				return { 1, 1, 2 };
			case PixelFormat::Depth32Float:
			case PixelFormat::Depth24Unorm_Stencil8:
			case PixelFormat::Depth32Float_Stencil8:
				return { 1, 1, 4 };
			default:
				return { 1, 1, 0 };
		}
	}

	/**
	 * The tile size in pixels of a sparse tile of `tileSizeInBytes` bytes: the blocks that fit in the tile, laid out as
	 * squarely as a power of two allows, the width growing first (a 1D texture in a row), and a multisample texture
	 * holding `sampleCount` samples of every block. {0, 0, 0} when no block fits or the format or texture type has no
	 * tile.
	 */
	static constexpr Size sparseTileSizeFromBytes(TextureType textureType, const TexelBlock& block, uint32_t sampleCount, size_t tileSizeInBytes) {
		if (block.bytes == 0 || sampleCount == 0) {
			return { 0, 0, 0 };
		}
		size_t blocksPerTile = tileSizeInBytes / (block.bytes * sampleCount);
		if (blocksPerTile == 0) {
			return { 0, 0, 0 };
		}
		switch (textureType) {
			case TextureType::e1D:
			case TextureType::e1DArray:
				return { blocksPerTile * block.width, 1, 1 };
			// QUIRK: the tile of a 3D texture is the tile of a 2D one, one slice deep: {w, h, 1} with the same width and
			// height as for TextureType::e2D, not a box. Not documented. Evidence: black-box observation of
			// sparseTileSizeWithTextureType:pixelFormat:sampleCount:sparsePageSize: on an Apple M2, macOS 27.0.1
			// (tier 2), where every format probed (color, depth, stencil, compressed) answers the same for
			// MTLTextureType3D as for MTLTextureType2D at all three page sizes; other GPUs were not observed.
			// Test: test/device-info, "the tile of a 3D texture is one slice deep".
			case TextureType::e3D:
			case TextureType::e2D:
			case TextureType::e2DArray:
			case TextureType::e2DMultisample:
			case TextureType::eCube:
			case TextureType::eCubeArray:
			case TextureType::e2DMultisampleArray: {
				size_t bw = 1;
				size_t bh = 1;
				bool growWidth = true;
				while (bw * bh * 2 <= blocksPerTile) {
					if (growWidth) {
						bw *= 2;
					} else {
						bh *= 2;
					}
					growWidth = !growWidth;
				}
				return { bw * block.width, bh * block.height, 1 };
			}
			default:
				return { 0, 0, 0 };
		}
	}
};
