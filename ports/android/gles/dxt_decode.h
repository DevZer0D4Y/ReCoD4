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

// True when a DXT1 image uses its 1-bit transparency (a block with c0 <= c1 that
// selects colour index 3).
bool Dxt1UsesAlpha(const uint8_t *data, size_t size, uint32_t width, uint32_t height);

// Packs RGBA8 (R, G, B, A byte order) into RGB565 texels for GL_UNSIGNED_SHORT_5_6_5.
void PackRgb565(const std::vector<uint8_t> &rgba, std::vector<uint16_t> &out);

enum class Packed16 : uint8_t { R5G6B5, X1R5G5B5, A1R5G5B5, A4R4G4B4 };

// Expands little-endian 16-bit texels to RGBA8 (R, G, B, A byte order).
void Expand16Bit(Packed16 kind, const uint8_t *data, size_t size, size_t texels, std::vector<uint8_t> &out);

} // namespace kisak::gles
