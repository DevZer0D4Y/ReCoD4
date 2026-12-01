#pragma once
// CPU texture conversions for GPUs without the matching formats. The decoders
// are the ones the Metal backend uses (ports/ios/d3d9/metal/metal_backend.mm);
// they output RGBA8 in R, G, B, A byte order for direct GL_RGBA8 uploads.

#include <cstddef>
#include <cstdint>
#include <vector>

namespace kisak::gles {

enum class DxtKind : uint8_t { DXT1, DXT3, DXT5 };

// Decodes one DXT image level to width * height RGBA8 texels.
void DecodeDxt(DxtKind kind, const uint8_t *data, size_t size, uint32_t width, uint32_t height, std::vector<uint8_t> &out);

enum class Packed16 : uint8_t { R5G6B5, X1R5G5B5, A1R5G5B5, A4R4G4B4 };

// Expands little-endian 16-bit texels to RGBA8 (R, G, B, A byte order).
void Expand16Bit(Packed16 kind, const uint8_t *data, size_t size, size_t texels, std::vector<uint8_t> &out);

} // namespace kisak::gles
