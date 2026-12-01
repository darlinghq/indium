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
	 * A tile size as Vulkan reports it (VkSparseImageFormatProperties::imageGranularity, which is in texels, or
	 * in blocks for a block-compressed format) in pixels, which is what Metal's sparseTileSize is in.
	 */
	static constexpr Size sparseTileSizeInPixels(Size granularity, const TexelBlock& block) {
		return { granularity.width * block.width, granularity.height * block.height, granularity.depth };
	}

	/**
	 * The tile size in pixels of a tile of `tileSizeInBytes` bytes when the device does not report one: the
	 * blocks that fit in the tile, laid out as squarely as a power of two allows (a 1D texture in a row).
	 * {0, 0, 0} when no block fits or the format or texture type has no tile.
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
			case TextureType::e3D: {
				size_t bw = 1;
				size_t bh = 1;
				size_t bd = 1;
				while (bw * bh * bd * 2 <= blocksPerTile) {
					if (bw <= bh && bw <= bd) {
						bw *= 2;
					} else if (bh <= bd) {
						bh *= 2;
					} else {
						bd *= 2;
					}
				}
				return { bw * block.width, bh * block.height, bd };
			}
			default:
				return { 0, 0, 0 };
		}
	}
};
