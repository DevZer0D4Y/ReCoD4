#include "dxt_decode.h"

#include <cstring>

namespace kisak::gles {

namespace {

void ExpandRgb565(uint16_t c, uint8_t *rgba)
{
    const int r = (c >> 11) & 31, g = (c >> 5) & 63, b = c & 31;
    rgba[0] = static_cast<uint8_t>((r << 3) | (r >> 2));
    rgba[1] = static_cast<uint8_t>((g << 2) | (g >> 4));
    rgba[2] = static_cast<uint8_t>((b << 3) | (b >> 2));
    rgba[3] = 255;
}

void DecodeColorBlock(const uint8_t *block, bool allowTransparent, uint8_t texels[16][4])
{
    const uint16_t c0 = static_cast<uint16_t>(block[0] | (block[1] << 8));
    const uint16_t c1 = static_cast<uint16_t>(block[2] | (block[3] << 8));
    uint8_t palette[4][4];
    ExpandRgb565(c0, palette[0]);
    ExpandRgb565(c1, palette[1]);
    if (c0 > c1 || !allowTransparent)
    {
        for (int k = 0; k < 3; ++k)
        {
            palette[2][k] = static_cast<uint8_t>((2 * palette[0][k] + palette[1][k]) / 3);
            palette[3][k] = static_cast<uint8_t>((palette[0][k] + 2 * palette[1][k]) / 3);
        }
        palette[2][3] = palette[3][3] = 255;
    }
    else
    {
        for (int k = 0; k < 3; ++k)
            palette[2][k] = static_cast<uint8_t>((palette[0][k] + palette[1][k]) / 2);
        palette[2][3] = 255;
        palette[3][0] = palette[3][1] = palette[3][2] = palette[3][3] = 0;
    }
    const uint32_t indices = block[4] | (block[5] << 8) | (block[6] << 16) | (static_cast<uint32_t>(block[7]) << 24);
    for (int i = 0; i < 16; ++i)
        memcpy(texels[i], palette[(indices >> (2 * i)) & 3], 4);
}

} // namespace

void DecodeDxt(DxtKind kind, const uint8_t *data, size_t size, uint32_t width, uint32_t height, std::vector<uint8_t> &out)
{
    const uint32_t blocksX = (width + 3) / 4;
    const uint32_t blocksY = (height + 3) / 4;
    const size_t blockBytes = kind == DxtKind::DXT1 ? 8 : 16;
    out.assign(static_cast<size_t>(width) * height * 4, 0);
    if (size < static_cast<size_t>(blocksX) * blocksY * blockBytes)
        return;
    uint8_t texels[16][4];
    for (uint32_t by = 0; by < blocksY; ++by)
    {
        for (uint32_t bx = 0; bx < blocksX; ++bx)
        {
            const uint8_t *block = data + (static_cast<size_t>(by) * blocksX + bx) * blockBytes;
            if (kind == DxtKind::DXT1)
            {
                DecodeColorBlock(block, true, texels);
            }
            else if (kind == DxtKind::DXT3)
            {
                DecodeColorBlock(block + 8, false, texels);
                for (int i = 0; i < 16; ++i)
                    texels[i][3] = static_cast<uint8_t>(((block[i / 2] >> ((i & 1) * 4)) & 0xF) * 17);
            }
            else
            {
                DecodeColorBlock(block + 8, false, texels);
                const uint8_t a0 = block[0], a1 = block[1];
                uint8_t alphas[8] = {a0, a1};
                if (a0 > a1)
                    for (int i = 1; i < 7; ++i)
                        alphas[i + 1] = static_cast<uint8_t>(((7 - i) * a0 + i * a1) / 7);
                else
                {
                    for (int i = 1; i < 5; ++i)
                        alphas[i + 1] = static_cast<uint8_t>(((5 - i) * a0 + i * a1) / 5);
                    alphas[6] = 0;
                    alphas[7] = 255;
                }
                uint64_t bits = 0;
                for (int i = 0; i < 6; ++i)
                    bits |= static_cast<uint64_t>(block[2 + i]) << (8 * i);
                for (int i = 0; i < 16; ++i)
                    texels[i][3] = alphas[(bits >> (3 * i)) & 7];
            }
            for (uint32_t ty = 0; ty < 4; ++ty)
            {
                const uint32_t y = by * 4 + ty;
                if (y >= height)
                    break;
                for (uint32_t tx = 0; tx < 4; ++tx)
                {
                    const uint32_t x = bx * 4 + tx;
                    if (x >= width)
                        break;
                    memcpy(&out[(static_cast<size_t>(y) * width + x) * 4], texels[ty * 4 + tx], 4);
                }
            }
        }
    }
}

bool Dxt1UsesAlpha(const uint8_t *data, size_t size, uint32_t width, uint32_t height)
{
    const size_t blocks = static_cast<size_t>((width + 3) / 4) * ((height + 3) / 4);
    if (size < blocks * 8)
        return true; // malformed: keep the lossless format
    for (size_t i = 0; i < blocks; ++i)
    {
        const uint8_t *block = data + i * 8;
        const uint16_t c0 = static_cast<uint16_t>(block[0] | (block[1] << 8));
        const uint16_t c1 = static_cast<uint16_t>(block[2] | (block[3] << 8));
        if (c0 > c1)
            continue;
        const uint32_t indices = block[4] | (block[5] << 8) | (block[6] << 16) | (static_cast<uint32_t>(block[7]) << 24);
        for (int t = 0; t < 16; ++t)
            if (((indices >> (2 * t)) & 3) == 3)
                return true;
    }
    return false;
}

void PackRgb565(const std::vector<uint8_t> &rgba, std::vector<uint16_t> &out)
{
    const size_t texels = rgba.size() / 4;
    out.resize(texels);
    for (size_t i = 0; i < texels; ++i)
    {
        const uint8_t *p = &rgba[i * 4];
        // Round to nearest rather than truncate.
        const uint32_t r = (p[0] * 31u + 127u) / 255u, g = (p[1] * 63u + 127u) / 255u, b = (p[2] * 31u + 127u) / 255u;
        out[i] = static_cast<uint16_t>((r << 11) | (g << 5) | b);
    }
}

void Expand16Bit(Packed16 kind, const uint8_t *data, size_t size, size_t texels, std::vector<uint8_t> &out)
{
    out.assign(texels * 4, 0);
    if (size < texels * 2)
        return;
    for (size_t i = 0; i < texels; ++i)
    {
        const uint16_t v = static_cast<uint16_t>(data[i * 2] | (data[i * 2 + 1] << 8));
        uint8_t r, g, b, a = 255;
        switch (kind)
        {
        case Packed16::R5G6B5:
            r = static_cast<uint8_t>(((v >> 11) & 31) * 255 / 31);
            g = static_cast<uint8_t>(((v >> 5) & 63) * 255 / 63);
            b = static_cast<uint8_t>((v & 31) * 255 / 31);
            break;
        case Packed16::A4R4G4B4:
            a = static_cast<uint8_t>(((v >> 12) & 15) * 17);
            r = static_cast<uint8_t>(((v >> 8) & 15) * 17);
            g = static_cast<uint8_t>(((v >> 4) & 15) * 17);
            b = static_cast<uint8_t>((v & 15) * 17);
            break;
        default:
            if (kind == Packed16::A1R5G5B5)
                a = (v & 0x8000) ? 255 : 0;
            r = static_cast<uint8_t>(((v >> 10) & 31) * 255 / 31);
            g = static_cast<uint8_t>(((v >> 5) & 31) * 255 / 31);
            b = static_cast<uint8_t>((v & 31) * 255 / 31);
            break;
        }
        out[i * 4] = r;
        out[i * 4 + 1] = g;
        out[i * 4 + 2] = b;
        out[i * 4 + 3] = a;
    }
}

} // namespace kisak::gles
