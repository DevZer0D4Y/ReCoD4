#pragma once

// Direct3D 9 shader model 3 bytecode to GLSL ES 3.00.
//
// The Android counterpart of ports/ios/d3d9/metal/dx9_msl_translator. It reads
// the ps_3_0/vs_3_0 programs COD4 ships inside its fastfiles and emits one GLSL
// vertex or fragment shader per program, reporting the same metadata the Metal
// translator does (semantics, samplers, constant range), so the GLES backend can
// reuse the Metal backend's binding model.
//
// Conventions of the generated code (see gles_backend.cpp for the other side):
// - Float constants live in one std140 uniform block per stage (`vec4 VC[N]` or
//   `vec4 PC[N]`),
//   where N is the highest register read plus one. `def` constants are baked in.
// - Vertex attributes use fixed locations from AttributeSlot(); D3DCOLOR inputs
//   (BGRA bytes) are swizzled in the shader because GLES has no BGRA vertex format.
// - Varyings are matched by name, `v_<usage><index>`.
// - Samplers bind to texture unit = register for pixel shaders and 16 + register
//   for vertex shaders, mirroring the D3D9 sampler numbering.
// - The vertex shader applies the Direct3D 9 half-pixel offset, converts the
//   [0, w] clip depth to GL's [-w, w], and flips y so render targets keep the
//   Direct3D row order (row 0 = top). The backend flips once more at present.
// - Alpha test runs at the end of the fragment shader.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "dx9_msl_translator.h" // shared semantic/sampler types and AttributeSlot()

namespace kisak::gles {

using kisak::metal::ShaderSemantic;
using kisak::metal::ShaderSampler;
using kisak::metal::AttributeSlot;

struct GlslOptions
{
    // Samplers (by register) bound to depth textures; they become sampler2DShadow
    // and compare against coord.z like a Direct3D 9 hardware shadow map.
    uint32_t depthSamplerMask = 0;
    // Varyings written by the paired vertex shader (pixel shaders only), same
    // bit layout as kisak::metal::TranslateOptions::availableVaryings.
    uint32_t availableVaryings = 0xFFFFFFFF;
    // Vertex inputs (bits by AttributeSlot) fed by D3DDECLTYPE_D3DCOLOR.
    uint32_t bgraInputMask = 0;
};

struct GlslShader
{
    bool pixel = false;
    std::string source;
    std::vector<ShaderSemantic> inputs;
    std::vector<ShaderSemantic> outputs;
    std::vector<ShaderSampler> samplers;
    uint32_t constantCount = 0; // highest float constant register read, plus one
    std::string error;
};

// Uniform block names and binding points used by the generated code.
inline constexpr const char *kVertexConstantBlock = "KisakVSConstants";
inline constexpr const char *kPixelConstantBlock = "KisakPSConstants";
inline constexpr uint32_t kVertexConstantBinding = 0;
inline constexpr uint32_t kPixelConstantBinding = 1;
// vec4 uniforms: vertex (halfPixel.xy), fragment (alphaFunc, alphaRef).
inline constexpr const char *kVertexParamsUniform = "kisak_vs_params";
inline constexpr const char *kPixelParamsUniform = "kisak_ps_params";
inline constexpr uint32_t kVertexSamplerBase = 16;

// Name of the GLSL sampler uniform for a register.
std::string SamplerUniformName(bool pixel, uint32_t reg);
// Name of the vertex attribute for an attribute slot.
std::string AttributeName(int slot);

bool TranslateShader(const uint32_t *tokens, size_t tokenCount, const GlslOptions &options, GlslShader &out);

} // namespace kisak::gles
