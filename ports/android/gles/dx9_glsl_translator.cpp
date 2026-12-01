#include "dx9_glsl_translator.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdio>
#include <cstring>
#include <limits>
#include <map>
#include <set>

// Mirrors ports/ios/d3d9/metal/dx9_msl_translator.cpp instruction for
// instruction; only the spelling of the output language differs. Keep the two
// in step: a shader that works on iOS must translate here too.

namespace kisak::gles {

using namespace kisak::metal; // usage and texture-type enumerations

namespace {

enum : uint32_t
{
    OpNop = 0, OpMov = 1, OpAdd = 2, OpSub = 3, OpMad = 4, OpMul = 5, OpRcp = 6, OpRsq = 7, OpDp3 = 8, OpDp4 = 9,
    OpMin = 10, OpMax = 11, OpSlt = 12, OpSge = 13, OpExp = 14, OpLog = 15, OpLit = 16, OpDst = 17, OpLrp = 18,
    OpFrc = 19, OpM4x4 = 20, OpM4x3 = 21, OpM3x4 = 22, OpM3x3 = 23, OpM3x2 = 24, OpCall = 25, OpCallNz = 26,
    OpLoop = 27, OpRet = 28, OpEndLoop = 29, OpLabel = 30, OpDcl = 31, OpPow = 32, OpCrs = 33, OpSgn = 34,
    OpAbs = 35, OpNrm = 36, OpSinCos = 37, OpRep = 38, OpEndRep = 39, OpIf = 40, OpIfc = 41, OpElse = 42,
    OpEndIf = 43, OpBreak = 44, OpBreakC = 45, OpMova = 46, OpDefB = 47, OpDefI = 48,
    OpTexCoord = 64, OpTexKill = 65, OpTex = 66, OpCnd = 80, OpDef = 81, OpCmp = 88, OpDp2Add = 90, OpDsx = 91,
    OpDsy = 92, OpTexLdd = 93, OpTexLdl = 95,
    OpComment = 0xFFFE, OpEnd = 0xFFFF,
};

enum : uint32_t
{
    RegTemp = 0, RegInput = 1, RegConst = 2, RegTexture = 3, RegRastOut = 4, RegAttrOut = 5, RegOutput = 6,
    RegConstInt = 7, RegColorOut = 8, RegDepthOut = 9, RegSampler = 10, RegConstBool = 14, RegLoop = 15,
    RegMiscType = 17, RegLabel = 18, RegPredicate = 19,
};

uint32_t RegisterType(uint32_t token) { return ((token >> 28) & 0x7) | ((token >> 8) & 0x18); }
uint32_t RegisterNumber(uint32_t token) { return token & 0x7FF; }
bool IsRelative(uint32_t token) { return (token & 0x2000) != 0; }

const char *UsageName(uint8_t usage)
{
    switch (usage)
    {
    case kUsagePosition: return "position";
    case kUsageBlendWeight: return "blendweight";
    case kUsageBlendIndices: return "blendindices";
    case kUsageNormal: return "normal";
    case kUsagePointSize: return "psize";
    case kUsageTexCoord: return "texcoord";
    case kUsageTangent: return "tangent";
    case kUsageBinormal: return "binormal";
    case kUsageTessFactor: return "tessfactor";
    case kUsagePositionT: return "positiont";
    case kUsageColor: return "color";
    case kUsageFog: return "fog";
    case kUsageDepth: return "depth";
    case kUsageSample: return "samp";
    default: return "usage";
    }
}

std::string VaryingName(uint8_t usage, uint8_t index)
{
    return std::string("v_") + UsageName(usage) + std::to_string(index);
}

std::string FloatLiteral(float value)
{
    // GLSL ES has no INFINITY/NAN spellings; build them from arithmetic the
    // compiler cannot fold away at declaration.
    if (value != value)
        return "(0.0 / 0.0)";
    if (value == std::numeric_limits<float>::infinity())
        return "(1.0 / 0.0)";
    if (value == -std::numeric_limits<float>::infinity())
        return "(-1.0 / 0.0)";
    char buffer[64];
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value, std::chars_format::general, 9);
    std::string text(buffer, result.ptr);
    if (text.find_first_of(".e") == std::string::npos)
        text += ".0";
    else if (text.find('.') == std::string::npos)
    {
        // "1e+20" is not a valid GLSL float literal without a decimal point.
        const size_t e = text.find('e');
        text.insert(e, ".0");
    }
    return text;
}

int VaryingBit(uint8_t usage, uint8_t index)
{
    switch (usage)
    {
    case kUsageTexCoord: return index < 8 ? index : -1;
    case kUsageColor: return index < 2 ? 8 + index : -1;
    case kUsageFog: return index == 0 ? 10 : -1;
    case kUsageNormal: return index == 0 ? 11 : -1;
    case kUsageTangent: return index == 0 ? 12 : -1;
    case kUsageBinormal: return index == 0 ? 13 : -1;
    default: return -1;
    }
}

struct Instruction
{
    uint32_t opcode = 0;
    uint32_t controls = 0;
    const uint32_t *params = nullptr;
    uint32_t length = 0;
};

class Translator
{
public:
    Translator(const uint32_t *tokens, size_t count, const GlslOptions &options, GlslShader &out)
        : m_tokens(tokens), m_count(count), m_options(options), m_out(out)
    {
    }

    bool Run()
    {
        if (m_count < 2)
            return Fail("program too short");
        const uint32_t version = m_tokens[0];
        m_out.pixel = (version >> 16) == 0xFFFF;
        if (!m_out.pixel && (version >> 16) != 0xFFFE)
            return Fail("unknown shader version token");
        if (((version >> 8) & 0xFF) != 3)
            return Fail("only shader model 3 is supported");
        if (!Decode() || !Collect() || !Emit())
            return false;
        return true;
    }

private:
    bool Fail(const std::string &message)
    {
        if (m_out.error.empty())
            m_out.error = message;
        return false;
    }

    bool Decode()
    {
        size_t pos = 1;
        while (pos < m_count)
        {
            const uint32_t token = m_tokens[pos];
            const uint32_t opcode = token & 0xFFFF;
            if (opcode == OpEnd)
                return true;
            if (opcode == OpComment)
            {
                pos += 1 + ((token >> 16) & 0x7FFF);
                continue;
            }
            Instruction instruction;
            instruction.opcode = opcode;
            instruction.controls = (token >> 16) & 0xFF;
            instruction.length = (token >> 24) & 0x0F;
            instruction.params = m_tokens + pos + 1;
            if (pos + 1 + instruction.length > m_count)
                return Fail("instruction runs past the end of the program");
            m_instructions.push_back(instruction);
            pos += 1 + instruction.length;
        }
        return Fail("missing end token");
    }

    bool Collect()
    {
        for (const Instruction &in : m_instructions)
        {
            if (in.opcode == OpDcl)
            {
                if (in.length < 2)
                    return Fail("malformed dcl");
                const uint32_t usageToken = in.params[0];
                const uint32_t reg = in.params[1];
                const uint32_t type = RegisterType(reg);
                const uint16_t number = static_cast<uint16_t>(RegisterNumber(reg));
                if (type == RegSampler)
                {
                    ShaderSampler sampler;
                    sampler.reg = number;
                    sampler.type = static_cast<uint8_t>((usageToken >> 27) & 0xF);
                    m_out.samplers.push_back(sampler);
                    continue;
                }
                ShaderSemantic semantic;
                semantic.usage = static_cast<uint8_t>(usageToken & 0x1F);
                semantic.index = static_cast<uint8_t>((usageToken >> 16) & 0xF);
                semantic.reg = number;
                if (type == RegInput)
                    m_out.inputs.push_back(semantic);
                else if (type == RegOutput)
                    m_out.outputs.push_back(semantic);
                else if (type == RegMiscType)
                    return Fail("vPos/vFace inputs are not supported");
                else
                    return Fail("dcl on unsupported register type " + std::to_string(type));
            }
            else if (in.opcode == OpDef)
            {
                if (in.length < 5)
                    return Fail("malformed def");
                std::array<float, 4> value{};
                for (int i = 0; i < 4; ++i)
                    memcpy(&value[i], &in.params[1 + i], sizeof(float));
                m_defs[RegisterNumber(in.params[0])] = value;
            }
            else if (in.opcode == OpDefI)
            {
                if (in.length < 5)
                    return Fail("malformed defi");
                std::array<int32_t, 4> value{};
                for (int i = 0; i < 4; ++i)
                    value[i] = static_cast<int32_t>(in.params[1 + i]);
                m_defIs[RegisterNumber(in.params[0])] = value;
            }
            else if (in.opcode == OpDefB)
            {
            }
            else
            {
                for (uint32_t i = 0; i < in.length; ++i)
                    NoteRegister(in.params[i]);
            }
        }
        return m_out.error.empty();
    }

    void NoteRegister(uint32_t token)
    {
        const uint32_t type = RegisterType(token);
        const uint32_t number = RegisterNumber(token);
        switch (type)
        {
        case RegTemp: m_maxTemp = std::max(m_maxTemp, number + 1); break;
        case RegColorOut: m_colorOutputs.insert(number); break;
        case RegOutput: m_maxOutput = std::max(m_maxOutput, number + 1); break;
        case RegInput: m_maxInput = std::max(m_maxInput, number + 1); break;
        default: break;
        }
    }

    // ---------------------------------------------------------------------
    // Expressions (every register expression is a vec4)

    std::string RegisterName(uint32_t token, uint32_t offset = 0)
    {
        if (IsRelative(token))
        {
            Fail("relative addressing is not supported");
            return "vec4(0.0)";
        }
        const uint32_t type = RegisterType(token);
        const uint32_t number = RegisterNumber(token) + offset;
        switch (type)
        {
        case RegTemp: return "r" + std::to_string(number);
        case RegInput: return "v" + std::to_string(number);
        case RegConst:
            if (m_defs.count(number))
                return "k" + std::to_string(number);
            m_out.constantCount = std::max(m_out.constantCount, number + 1);
            return ConstantArray() + "[" + std::to_string(number) + "]";
        case RegOutput: return "o" + std::to_string(number);
        case RegColorOut: return "oC" + std::to_string(number);
        default:
            Fail("unsupported register type " + std::to_string(type));
            return "vec4(0.0)";
        }
    }

    std::string Source(uint32_t token)
    {
        std::string expr = RegisterName(token);
        const uint32_t swizzle = (token >> 16) & 0xFF;
        if (swizzle != 0xE4)
        {
            static const char components[] = "xyzw";
            expr += '.';
            for (int i = 0; i < 4; ++i)
                expr += components[(swizzle >> (2 * i)) & 3];
        }
        switch ((token >> 24) & 0xF)
        {
        case 0: return expr;
        case 1: return "(-" + expr + ")";
        case 2: return "(" + expr + " - 0.5)";
        case 3: return "(0.5 - " + expr + ")";
        case 4: return "(2.0 * " + expr + " - 1.0)";
        case 5: return "(1.0 - 2.0 * " + expr + ")";
        case 6: return "(1.0 - " + expr + ")";
        case 7: return "(2.0 * " + expr + ")";
        case 8: return "(-2.0 * " + expr + ")";
        case 11: return "abs(" + expr + ")";
        case 12: return "(-abs(" + expr + "))";
        default:
            Fail("unsupported source modifier " + std::to_string((token >> 24) & 0xF));
            return expr;
        }
    }

    std::string MaskString(uint32_t token)
    {
        static const char components[] = "xyzw";
        std::string mask;
        const uint32_t bits = (token >> 16) & 0xF;
        for (int i = 0; i < 4; ++i)
            if (bits & (1u << i))
                mask += components[i];
        return mask;
    }

    void Assign(uint32_t destToken, const std::string &value)
    {
        const std::string name = RegisterName(destToken);
        const bool saturate = (((destToken >> 20) & 0xF) & 0x1) != 0;
        const std::string expr = saturate ? "clamp(" + value + ", 0.0, 1.0)" : value;
        const std::string mask = MaskString(destToken);
        if (mask.empty())
            return;
        if (mask == "xyzw")
            Line(name + " = " + expr + ";");
        else
            Line(name + "." + mask + " = (" + expr + ")." + mask + ";");
    }

    void Line(const std::string &text)
    {
        m_body.append(static_cast<size_t>(m_depth + 1) * 4, ' ');
        m_body += text;
        m_body += '\n';
    }

    bool VaryingAvailable(const ShaderSemantic &input) const
    {
        const int bit = VaryingBit(input.usage, input.index);
        return bit < 0 || ((m_options.availableVaryings >> bit) & 1);
    }

    const ShaderSampler *FindSampler(uint32_t reg) const
    {
        for (const ShaderSampler &sampler : m_out.samplers)
            if (sampler.reg == reg)
                return &sampler;
        return nullptr;
    }

    bool IsDepthSampler(const ShaderSampler &sampler) const
    {
        return sampler.type != kTextureCube && sampler.type != kTextureVolume && ((m_options.depthSamplerMask >> sampler.reg) & 1);
    }

    std::string Sample(const Instruction &in)
    {
        const uint32_t samplerToken = in.params[2];
        if (RegisterType(samplerToken) != RegSampler)
        {
            Fail("texture sample without a sampler register");
            return "vec4(0.0)";
        }
        const uint32_t reg = RegisterNumber(samplerToken);
        const ShaderSampler *sampler = FindSampler(reg);
        if (!sampler)
        {
            // Sampling an undeclared sampler reads the 2D dummy; declare it so the program links.
            ShaderSampler implicit;
            implicit.reg = static_cast<uint16_t>(reg);
            implicit.type = kTexture2D;
            m_out.samplers.push_back(implicit);
            sampler = &m_out.samplers.back();
        }
        const uint8_t type = sampler->type == kTextureUnknown ? kTexture2D : sampler->type;
        const std::string coord = Source(in.params[1]);
        const std::string smp = SamplerUniformName(m_out.pixel, reg);
        const bool depth = IsDepthSampler(*sampler);
        const std::string swizzle = [&] {
            const uint32_t sw = (samplerToken >> 16) & 0xFF;
            if (sw == 0xE4)
                return std::string();
            static const char components[] = "xyzw";
            std::string text = ".";
            for (int i = 0; i < 4; ++i)
                text += components[(sw >> (2 * i)) & 3];
            return text;
        }();

        const bool lod = in.opcode == OpTexLdl || !m_out.pixel;
        const bool grad = !lod && in.opcode == OpTexLdd;
        const bool bias = !lod && !grad && (in.controls & 2);
        const bool project = in.opcode == OpTex && (in.controls & 1);
        const char *components = type == kTextureCube || type == kTextureVolume ? ".xyz" : ".xy";
        std::string result;
        if (depth)
        {
            const std::string uv = project ? "(" + coord + ".xy / " + coord + ".w)" : coord + ".xy";
            const std::string ref = project ? "(" + coord + ".z / " + coord + ".w)" : coord + ".z";
            if (lod)
                result = "vec4(textureLod(" + smp + ", vec3(" + uv + ", " + ref + "), 0.0))";
            else
                result = "vec4(texture(" + smp + ", vec3(" + uv + ", " + ref + ")))";
        }
        else
        {
            std::string uv;
            if (project && type != kTextureCube)
                uv = "(" + coord + components + " / " + coord + ".w)";
            else
                uv = coord + components;
            if (lod)
                result = "textureLod(" + smp + ", " + uv + ", " + coord + ".w)";
            else if (grad)
            {
                const std::string dx = Source(in.params[3]);
                const std::string dy = Source(in.params[4]);
                result = "textureGrad(" + smp + ", " + uv + ", " + dx + components + ", " + dy + components + ")";
            }
            else if (bias)
                result = "texture(" + smp + ", " + uv + ", " + coord + ".w)";
            else
                result = "texture(" + smp + ", " + uv + ")";
        }
        return result + swizzle;
    }

    std::string MatrixRows(const Instruction &in, int rows, int columns)
    {
        const std::string vec = Source(in.params[1]);
        std::string components = columns == 4 ? "" : ".xyz";
        std::string result = "vec4(";
        for (int row = 0; row < 4; ++row)
        {
            if (row)
                result += ", ";
            if (row < rows)
                result += "dot(" + vec + components + ", " + RegisterName(in.params[2], static_cast<uint32_t>(row)) + components + ")";
            else
                result += "0.0";
        }
        return result + ")";
    }

    bool EmitInstruction(const Instruction &in)
    {
        auto src = [&](uint32_t i) { return Source(in.params[i]); };
        const uint32_t dest = in.length ? in.params[0] : 0;
        switch (in.opcode)
        {
        case OpNop:
        case OpDcl:
        case OpDef:
        case OpDefI:
        case OpDefB:
            return true;
        case OpMov: Assign(dest, src(1)); return true;
        case OpAdd: Assign(dest, src(1) + " + " + src(2)); return true;
        case OpSub: Assign(dest, src(1) + " - " + src(2)); return true;
        case OpMul: Assign(dest, src(1) + " * " + src(2)); return true;
        case OpMad: Assign(dest, src(1) + " * " + src(2) + " + " + src(3)); return true;
        case OpRcp: Assign(dest, "vec4(1.0 / " + src(1) + ".x)"); return true;
        case OpRsq: Assign(dest, "vec4(inversesqrt(abs(" + src(1) + ".x)))"); return true;
        case OpDp3: Assign(dest, "vec4(dot(" + src(1) + ".xyz, " + src(2) + ".xyz))"); return true;
        case OpDp4: Assign(dest, "vec4(dot(" + src(1) + ", " + src(2) + "))"); return true;
        case OpMin: Assign(dest, "min(" + src(1) + ", " + src(2) + ")"); return true;
        case OpMax: Assign(dest, "max(" + src(1) + ", " + src(2) + ")"); return true;
        case OpSlt: Assign(dest, "vec4(lessThan(" + src(1) + ", " + src(2) + "))"); return true;
        case OpSge: Assign(dest, "vec4(greaterThanEqual(" + src(1) + ", " + src(2) + "))"); return true;
        case OpExp: Assign(dest, "vec4(exp2(" + src(1) + ".x))"); return true;
        case OpLog: Assign(dest, "vec4(log2(abs(" + src(1) + ".x)))"); return true;
        case OpLrp: Assign(dest, "mix(" + src(3) + ", " + src(2) + ", " + src(1) + ")"); return true;
        case OpFrc: Assign(dest, "fract(" + src(1) + ")"); return true;
        case OpM4x4: Assign(dest, MatrixRows(in, 4, 4)); return true;
        case OpM4x3: Assign(dest, MatrixRows(in, 3, 4)); return true;
        case OpM3x4: Assign(dest, MatrixRows(in, 4, 3)); return true;
        case OpM3x3: Assign(dest, MatrixRows(in, 3, 3)); return true;
        case OpPow: Assign(dest, "vec4(pow(abs(" + src(1) + ".x), " + src(2) + ".x))"); return true;
        case OpCrs: Assign(dest, "vec4(cross(" + src(1) + ".xyz, " + src(2) + ".xyz), 0.0)"); return true;
        case OpSgn: Assign(dest, "sign(" + src(1) + ")"); return true;
        case OpAbs: Assign(dest, "abs(" + src(1) + ")"); return true;
        case OpNrm: Assign(dest, src(1) + " * inversesqrt(max(dot(" + src(1) + ".xyz, " + src(1) + ".xyz), 1e-30))"); return true;
        case OpSinCos: Assign(dest, "vec4(cos(" + src(1) + ".x), sin(" + src(1) + ".x), 0.0, 0.0)"); return true;
        case OpCmp: Assign(dest, "mix(" + src(3) + ", " + src(2) + ", greaterThanEqual(" + src(1) + ", vec4(0.0)))"); return true;
        case OpCnd: Assign(dest, "mix(" + src(3) + ", " + src(2) + ", greaterThan(" + src(1) + ", vec4(0.5)))"); return true;
        case OpDp2Add: Assign(dest, "vec4(dot(" + src(1) + ".xy, " + src(2) + ".xy) + " + src(3) + ".x)"); return true;
        case OpDsx:
            if (!m_out.pixel)
                return Fail("dsx in a vertex shader");
            Assign(dest, "dFdx(" + src(1) + ")");
            return true;
        case OpDsy:
            if (!m_out.pixel)
                return Fail("dsy in a vertex shader");
            // The vertex shader's y flip makes GL window y grow towards the
            // Direct3D bottom row, so dFdy already has ddy's orientation.
            Assign(dest, "dFdy(" + src(1) + ")");
            return true;
        case OpTex:
        case OpTexLdl:
            if (in.length < 3)
                return Fail("malformed texture sample");
            Assign(dest, Sample(in));
            return true;
        case OpTexLdd:
            if (in.length < 5)
                return Fail("malformed texldd");
            Assign(dest, Sample(in));
            return true;
        case OpTexKill:
            if (!m_out.pixel)
                return Fail("texkill in a vertex shader");
            Line("if (any(lessThan(" + RegisterName(dest) + ".xyz, vec3(0.0))))");
            Line("    discard;");
            return true;
        case OpIfc:
        {
            static const char *const compares[] = {"?", ">", "==", ">=", "<", "!=", "<="};
            const uint32_t func = in.controls & 0x7;
            if (func < 1 || func > 6)
                return Fail("bad ifc comparison");
            Line("if (" + src(0) + ".x " + compares[func] + " " + src(1) + ".x)");
            Line("{");
            ++m_depth;
            return true;
        }
        case OpElse:
            --m_depth;
            Line("}");
            Line("else");
            Line("{");
            ++m_depth;
            return true;
        case OpEndIf:
            --m_depth;
            Line("}");
            return true;
        case OpRep:
        {
            const uint32_t token = in.params[0];
            if (RegisterType(token) != RegConstInt)
                return Fail("rep on a non-integer register");
            const auto def = m_defIs.find(RegisterNumber(token));
            if (def == m_defIs.end())
                return Fail("rep count comes from an undefined integer constant");
            const std::string counter = "rep" + std::to_string(m_repCount++);
            const int count = std::clamp(def->second[0], 0, 255);
            Line("for (int " + counter + " = 0; " + counter + " < " + std::to_string(count) + "; ++" + counter + ")");
            Line("{");
            ++m_depth;
            return true;
        }
        case OpEndRep:
            --m_depth;
            Line("}");
            return true;
        case OpBreak:
            Line("break;");
            return true;
        default:
            return Fail("unsupported opcode " + std::to_string(in.opcode));
        }
    }

    // ---------------------------------------------------------------------
    // Program

    std::string Header()
    {
        return "#version 300 es\n"
               "precision highp float;\n"
               "precision highp int;\n"
               "precision highp sampler2D;\n"
               "precision highp samplerCube;\n"
               "precision highp sampler3D;\n"
               "precision highp sampler2DShadow;\n\n";
    }

    std::string SamplerDeclarations()
    {
        std::string text;
        for (const ShaderSampler &sampler : m_out.samplers)
        {
            const char *type = IsDepthSampler(sampler)               ? "sampler2DShadow"
                               : sampler.type == kTextureCube   ? "samplerCube"
                               : sampler.type == kTextureVolume ? "sampler3D"
                                                                : "sampler2D";
            text += "uniform " + std::string(type) + " " + SamplerUniformName(m_out.pixel, sampler.reg) + ";\n";
        }
        return text;
    }

    // Members of instance-less uniform blocks share the program's global namespace,
    // so each stage names its constant array differently.
    std::string ConstantArray() const { return m_out.pixel ? "PC" : "VC"; }

    std::string ConstantBlock()
    {
        if (!m_out.constantCount)
            return {};
        return std::string("layout(std140) uniform ") + (m_out.pixel ? kPixelConstantBlock : kVertexConstantBlock) + "\n{\n    vec4 "
             + ConstantArray() + "[" + std::to_string(m_out.constantCount) + "];\n};\n";
    }

    std::string Declarations()
    {
        std::string text;
        for (uint32_t i = 0; i < m_maxTemp; ++i)
            text += "    vec4 r" + std::to_string(i) + " = vec4(0.0);\n";
        for (const auto &[reg, value] : m_defs)
            text += "    const vec4 k" + std::to_string(reg) + " = vec4(" + FloatLiteral(value[0]) + ", " + FloatLiteral(value[1]) + ", "
                  + FloatLiteral(value[2]) + ", " + FloatLiteral(value[3]) + ");\n";
        return text;
    }

    bool EmitBody()
    {
        for (const Instruction &in : m_instructions)
            if (!EmitInstruction(in))
                return false;
        if (m_depth != 0)
            return Fail("unbalanced if/endif");
        return m_out.error.empty();
    }

    bool Emit()
    {
        // The body is generated first: it discovers the constant range and any
        // implicitly declared samplers.
        if (!EmitBody())
            return false;
        return m_out.pixel ? EmitPixel() : EmitVertex();
    }

    bool EmitVertex()
    {
        std::string &s = m_out.source;
        s = Header();
        s += ConstantBlock();
        s += std::string("uniform vec4 ") + kVertexParamsUniform + ";\n";
        s += SamplerDeclarations();

        std::set<int> slots;
        for (const ShaderSemantic &input : m_out.inputs)
        {
            const int slot = AttributeSlot(input.usage, input.index);
            if (slot < 0)
                return Fail("vertex input " + std::string(UsageName(input.usage)) + std::to_string(input.index) + " has no attribute slot");
            if (slots.insert(slot).second)
                s += "layout(location = " + std::to_string(slot) + ") in vec4 " + AttributeName(slot) + ";\n";
        }

        const ShaderSemantic *position = nullptr;
        for (const ShaderSemantic &output : m_out.outputs)
        {
            if (output.usage == kUsagePosition && output.index == 0)
            {
                position = &output;
                continue;
            }
            if (output.usage == kUsagePointSize)
                continue;
            if (VaryingBit(output.usage, output.index) < 0)
                continue; // nothing a pixel shader could read
            s += "out vec4 " + VaryingName(output.usage, output.index) + ";\n";
        }
        if (!position)
            return Fail("vertex shader has no position output");

        s += "\nvoid main()\n{\n";
        s += Declarations();
        for (uint32_t i = 0; i < m_maxInput; ++i)
            s += "    vec4 v" + std::to_string(i) + " = vec4(0.0, 0.0, 0.0, 1.0);\n";
        for (const ShaderSemantic &input : m_out.inputs)
        {
            const int slot = AttributeSlot(input.usage, input.index);
            const bool bgra = (m_options.bgraInputMask >> slot) & 1;
            s += "    v" + std::to_string(input.reg) + " = " + AttributeName(slot) + (bgra ? ".zyxw" : "") + ";\n";
        }
        for (uint32_t i = 0; i < m_maxOutput; ++i)
            s += "    vec4 o" + std::to_string(i) + " = vec4(0.0);\n";
        s += "\n" + m_body + "\n";
        for (const ShaderSemantic &output : m_out.outputs)
        {
            const std::string reg = "o" + std::to_string(output.reg);
            if (&output == position)
                s += "    gl_Position = " + reg + ";\n";
            else if (output.usage == kUsagePointSize)
                s += "    gl_PointSize = " + reg + ".x;\n";
            else if (VaryingBit(output.usage, output.index) >= 0)
                s += "    " + VaryingName(output.usage, output.index) + " = " + reg + ";\n";
        }
        // Direct3D 9 pixel centres, Direct3D depth range and row order (see header).
        s += std::string("    gl_Position.xy += ") + kVertexParamsUniform + ".xy * gl_Position.w;\n";
        s += "    gl_Position.z = gl_Position.z * 2.0 - gl_Position.w;\n";
        s += "    gl_Position.y = -gl_Position.y;\n";
        s += "}\n";
        return true;
    }

    bool EmitPixel()
    {
        std::string &s = m_out.source;
        s = Header();
        s += ConstantBlock();
        s += std::string("uniform vec4 ") + kPixelParamsUniform + ";\n";
        s += SamplerDeclarations();

        std::set<std::string> declared;
        for (const ShaderSemantic &input : m_out.inputs)
        {
            if (input.usage == kUsagePosition)
                return Fail("pixel shader position input is not supported");
            if (!VaryingAvailable(input) || VaryingBit(input.usage, input.index) < 0)
                continue;
            const std::string name = VaryingName(input.usage, input.index);
            if (declared.insert(name).second)
                s += "in vec4 " + name + ";\n";
        }

        if (m_colorOutputs.empty())
            m_colorOutputs.insert(0);
        for (uint32_t index : m_colorOutputs)
            s += "layout(location = " + std::to_string(index) + ") out vec4 kisak_frag" + std::to_string(index) + ";\n";

        s += "\nvoid main()\n{\n";
        s += Declarations();
        for (uint32_t i = 0; i < m_maxInput; ++i)
            s += "    vec4 v" + std::to_string(i) + " = vec4(0.0);\n";
        for (const ShaderSemantic &input : m_out.inputs)
            if (VaryingAvailable(input) && VaryingBit(input.usage, input.index) >= 0)
                s += "    v" + std::to_string(input.reg) + " = " + VaryingName(input.usage, input.index) + ";\n";
        for (uint32_t index : m_colorOutputs)
            s += "    vec4 oC" + std::to_string(index) + " = vec4(0.0);\n";
        s += "\n" + m_body + "\n";
        // Fixed-function alpha test: params.x = D3DCMPFUNC (0 disabled), params.y = reference.
        const std::string p = kPixelParamsUniform;
        s += "    int alphaFunc = int(" + p + ".x);\n";
        s += "    if (alphaFunc != 0)\n    {\n";
        s += "        float a = oC0.a;\n        float ref = " + p + ".y;\n";
        s += "        bool pass = true;\n";
        s += "        if (alphaFunc == 1) pass = false;\n";
        s += "        else if (alphaFunc == 2) pass = a < ref;\n";
        s += "        else if (alphaFunc == 3) pass = a == ref;\n";
        s += "        else if (alphaFunc == 4) pass = a <= ref;\n";
        s += "        else if (alphaFunc == 5) pass = a > ref;\n";
        s += "        else if (alphaFunc == 6) pass = a != ref;\n";
        s += "        else if (alphaFunc == 7) pass = a >= ref;\n";
        s += "        if (!pass)\n            discard;\n    }\n";
        for (uint32_t index : m_colorOutputs)
            s += "    kisak_frag" + std::to_string(index) + " = oC" + std::to_string(index) + ";\n";
        s += "}\n";
        return true;
    }

    const uint32_t *m_tokens;
    size_t m_count;
    const GlslOptions &m_options;
    GlslShader &m_out;
    std::vector<Instruction> m_instructions;
    std::map<uint32_t, std::array<float, 4>> m_defs;
    std::map<uint32_t, std::array<int32_t, 4>> m_defIs;
    int m_repCount = 0;
    std::set<uint32_t> m_colorOutputs;
    uint32_t m_maxTemp = 0;
    uint32_t m_maxInput = 0;
    uint32_t m_maxOutput = 0;
    int m_depth = 0;
    std::string m_body;
};

} // namespace

std::string SamplerUniformName(bool pixel, uint32_t reg)
{
    return std::string(pixel ? "ps_s" : "vs_s") + std::to_string(reg);
}

std::string AttributeName(int slot)
{
    return "a_" + std::to_string(slot);
}

bool TranslateShader(const uint32_t *tokens, size_t tokenCount, const GlslOptions &options, GlslShader &out)
{
    out = GlslShader{};
    if (!tokens)
    {
        out.error = "no program";
        return false;
    }
    Translator translator(tokens, tokenCount, options, out);
    return translator.Run() && out.error.empty();
}

} // namespace kisak::gles
