// OpenGL ES 3 backend for the Direct3D 9 layer (ports/ios/d3d9/d3d9_apple.cpp).
//
// This implements the same plain-C++ interface as the Metal backend
// (ports/ios/d3d9/metal/metal_backend.h), so the D3D9 object model is shared
// unchanged between iOS and Android.
//
// Threading. Direct3D 9 objects are created and filled on the engine's loader
// threads while the renderer thread draws, but a GL context is current on one
// thread only. Every call is therefore recorded into one ordered command queue
// (resource creation and uploads, draws, clears, presents) and executed by a
// dedicated GL thread that owns the EGL context, the same way Metal encodes
// command buffers for the GPU. Recording copies whatever the call references
// (constants, upload data), so callers may reuse their memory immediately.
// The queue holds at most a couple of frames: Present blocks once the GL thread
// falls behind, which also paces the engine while no window exists.
//
// Conventions shared with the shader translator (dx9_glsl_translator.h): the
// vertex shader flips y, so render targets store rows in Direct3D order (row 0
// is the top) and Direct3D viewport/scissor coordinates apply unchanged. The
// flip also mirrors winding, so Direct3D's clockwise front faces are GL's
// default counter-clockwise front faces. Presenting flips once more.

#include "metal_backend.h"
#include "dx9_glsl_translator.h"
#include "dxt_decode.h"
#include "gles_platform.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>

#if defined(__ANDROID__)
#include <android/log.h>
#include <android/native_window.h>
#endif

// Platforms that present to a real window: Android (ANativeWindow) and the
// Switch (libnx NWindow). The Linux host runner renders offscreen.
#if defined(__ANDROID__) || defined(__SWITCH__)
#define KISAK_GLES_WINDOWED 1
#endif
#if defined(__SWITCH__)
extern "C" void KisakSwitch_SpreadThread(int preferredCore); // ports/switch/platform
struct NWindow;
extern "C" uint32_t nwindowGetDimensions(NWindow *window, uint32_t *width, uint32_t *height); // libnx
extern "C" uint32_t nwindowSetSwapInterval(NWindow *window, uint32_t swapInterval);          // libnx
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <deque>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <pthread.h>
#include <sys/stat.h>

#ifndef GL_COMPRESSED_RGBA_S3TC_DXT1_EXT
#define GL_COMPRESSED_RGBA_S3TC_DXT1_EXT 0x83F1
#define GL_COMPRESSED_RGBA_S3TC_DXT3_EXT 0x83F2
#define GL_COMPRESSED_RGBA_S3TC_DXT5_EXT 0x83F3
#endif
#ifndef GL_TEXTURE_MAX_ANISOTROPY_EXT
#define GL_TEXTURE_MAX_ANISOTROPY_EXT 0x84FE
#define GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT 0x84FF
#endif
#ifndef GL_CLAMP_TO_BORDER_EXT
#define GL_CLAMP_TO_BORDER_EXT 0x812D
#endif
#ifndef GL_TEXTURE_BORDER_COLOR_EXT
#define GL_TEXTURE_BORDER_COLOR_EXT 0x1004
#endif
#ifndef GL_MIRROR_CLAMP_TO_EDGE_EXT
#define GL_MIRROR_CLAMP_TO_EDGE_EXT 0x8743
#endif
#ifndef EGL_PLATFORM_SURFACELESS_MESA
#define EGL_PLATFORM_SURFACELESS_MESA 0x31DD
#endif
#ifndef EGL_CONTEXT_MAJOR_VERSION_KHR
#define EGL_CONTEXT_MAJOR_VERSION_KHR 0x3098
#define EGL_CONTEXT_MINOR_VERSION_KHR 0x30FB
#endif
#ifndef EGL_OPENGL_ES3_BIT_KHR
#define EGL_OPENGL_ES3_BIT_KHR 0x0040
#endif

namespace kisak::gles {
namespace {
void Log(const char *format, ...) __attribute__((format(printf, 1, 2)));
void Log(const char *format, ...)
{
    char message[2048];
    va_list args;
    va_start(args, format);
    vsnprintf(message, sizeof(message), format, args);
    va_end(args);
    fprintf(stderr, "GLES: %s\n", message);
#if defined(__ANDROID__)
    __android_log_print(ANDROID_LOG_INFO, "COD4Android", "GLES: %s", message);
#endif
}

void LogOnce(const std::string &message)
{
    static std::mutex lock;
    static std::unordered_set<std::string> seen;
    std::lock_guard<std::mutex> guard(lock);
    if (seen.insert(message).second)
        Log("%s", message.c_str());
}
} // namespace
} // namespace kisak::gles

namespace kisak::metal {

using kisak::gles::GlslOptions;
using kisak::gles::GlslShader;
using kisak::gles::Log;
using kisak::gles::LogOnce;

// ---------------------------------------------------------------------------
// Objects. Fields below "GL thread" are only touched by the GL thread.

struct Texture
{
    TextureDesc desc;
    // GL thread
    GLuint name = 0;
    GLenum target = GL_TEXTURE_2D;
    GLenum internalFormat = 0;
    GLenum uploadFormat = 0;
    GLenum uploadType = 0;
    uint32_t levels = 1;
    uint32_t bytesPerPixel = 4;
    bool depth = false;
    bool stencil = false;
    bool compressed = false;   // native S3TC upload
    bool decodeDxt = false;    // DXT expanded to RGBA8 on the CPU
    bool expand16 = false;     // 16-bit packed formats expanded to RGBA8
    bool swapRedBlue = false;  // BGRA bytes into an RGBA render target
    bool float32 = false;      // not filterable without OES_texture_float_linear
    bool noAlpha = false;      // X8 formats: alpha reads as one
    bool deferredStorage = false; // decoded DXT1: storage format chosen at the first upload
    bool rgb565 = false;          // decoded DXT1 without transparent texels, stored as RGB565
    // Mip levels that received data, one bit per level for each cube face. Sampling is
    // limited to the levels filled so far: GL drivers need not clear new storage.
    uint32_t uploadedLevels[6] = {};
    uint32_t readyLevels = 0;     // complete levels from level 0, over all faces
    int32_t appliedMaxLevel = -1; // GL_TEXTURE_MAX_LEVEL as last set
    bool uploadsChanged = false;
};

struct Buffer
{
    size_t length = 0;
    // GL thread
    GLuint name = 0;
    bool streaming = false;
    bool usedByDraw = false; // a draw read the current storage since it was (re)allocated
    // Storage released by DISCARD, oldest first. Each is reused once its fence
    // shows the GPU has finished every draw that read it.
    struct Retired
    {
        GLuint name;
        GLsync fence;
    };
    std::vector<Retired> retired;
};

struct Shader
{
    std::vector<uint32_t> tokens;
    GlslShader base; // translated with default options: semantics, samplers, constant range
    bool valid = false;
    uint32_t varyingMask = 0;
    // GL thread: compiled shader objects keyed by variant
    std::unordered_map<uint64_t, GLuint> objects;
    std::unordered_set<uint64_t> failed;
};

struct VertexLayout
{
    std::vector<VertexElement> elements;
};

namespace {

using kisak::gles::kPixelConstantBinding;
using kisak::gles::kVertexConstantBinding;
using kisak::gles::kVertexSamplerBase;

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

uint32_t LevelSize(uint32_t size, uint32_t level) { return std::max<uint32_t>(size >> level, 1u); }

uint32_t MaxLevels(uint32_t w, uint32_t h, uint32_t d)
{
    uint32_t levels = 1;
    uint32_t largest = std::max(w, std::max(h, d));
    while (largest > 1)
    {
        largest >>= 1;
        ++levels;
    }
    return levels;
}

bool IsDxt(Format format) { return format == Format::DXT1 || format == Format::DXT3 || format == Format::DXT5; }

uint32_t VertexCount(Primitive primitive, uint32_t primitives)
{
    switch (primitive)
    {
    case Primitive::PointList: return primitives;
    case Primitive::LineList: return primitives * 2;
    case Primitive::LineStrip: return primitives + 1;
    case Primitive::TriangleList: return primitives * 3;
    case Primitive::TriangleStrip:
    case Primitive::TriangleFan: return primitives + 2;
    default: return 0;
    }
}

GLenum PrimitiveMode(Primitive primitive)
{
    switch (primitive)
    {
    case Primitive::PointList: return GL_POINTS;
    case Primitive::LineList: return GL_LINES;
    case Primitive::LineStrip: return GL_LINE_STRIP;
    case Primitive::TriangleStrip: return GL_TRIANGLE_STRIP;
    case Primitive::TriangleFan: return GL_TRIANGLE_FAN;
    default: return GL_TRIANGLES;
    }
}

GLenum CompareFunction(Compare compare)
{
    switch (compare)
    {
    case Compare::Never: return GL_NEVER;
    case Compare::Less: return GL_LESS;
    case Compare::Equal: return GL_EQUAL;
    case Compare::LessEqual: return GL_LEQUAL;
    case Compare::Greater: return GL_GREATER;
    case Compare::NotEqual: return GL_NOTEQUAL;
    case Compare::GreaterEqual: return GL_GEQUAL;
    default: return GL_ALWAYS;
    }
}

GLenum StencilOperation(StencilOp op)
{
    switch (op)
    {
    case StencilOp::Zero: return GL_ZERO;
    case StencilOp::Replace: return GL_REPLACE;
    case StencilOp::IncrSat: return GL_INCR;
    case StencilOp::DecrSat: return GL_DECR;
    case StencilOp::Invert: return GL_INVERT;
    case StencilOp::Incr: return GL_INCR_WRAP;
    case StencilOp::Decr: return GL_DECR_WRAP;
    default: return GL_KEEP;
    }
}

GLenum BlendOperation(BlendOp op)
{
    switch (op)
    {
    case BlendOp::Subtract: return GL_FUNC_SUBTRACT;
    case BlendOp::RevSubtract: return GL_FUNC_REVERSE_SUBTRACT;
    case BlendOp::Min: return GL_MIN;
    case BlendOp::Max: return GL_MAX;
    default: return GL_FUNC_ADD;
    }
}

// D3DBLEND_BOTHSRCALPHA/BOTHINVSRCALPHA set both factors at once.
void BlendFactors(BlendFactor src, BlendFactor dst, GLenum &outSrc, GLenum &outDst)
{
    auto map = [](BlendFactor f) -> GLenum {
        switch (f)
        {
        case BlendFactor::Zero: return GL_ZERO;
        case BlendFactor::One: return GL_ONE;
        case BlendFactor::SrcColor: return GL_SRC_COLOR;
        case BlendFactor::InvSrcColor: return GL_ONE_MINUS_SRC_COLOR;
        case BlendFactor::SrcAlpha: return GL_SRC_ALPHA;
        case BlendFactor::InvSrcAlpha: return GL_ONE_MINUS_SRC_ALPHA;
        case BlendFactor::DestAlpha: return GL_DST_ALPHA;
        case BlendFactor::InvDestAlpha: return GL_ONE_MINUS_DST_ALPHA;
        case BlendFactor::DestColor: return GL_DST_COLOR;
        case BlendFactor::InvDestColor: return GL_ONE_MINUS_DST_COLOR;
        case BlendFactor::SrcAlphaSat: return GL_SRC_ALPHA_SATURATE;
        case BlendFactor::BlendFactor: return GL_CONSTANT_COLOR;
        case BlendFactor::InvBlendFactor: return GL_ONE_MINUS_CONSTANT_COLOR;
        default: return GL_ONE;
        }
    };
    if (src == BlendFactor::BothSrcAlpha)
    {
        outSrc = GL_SRC_ALPHA;
        outDst = GL_ONE_MINUS_SRC_ALPHA;
        return;
    }
    if (src == BlendFactor::BothInvSrcAlpha)
    {
        outSrc = GL_ONE_MINUS_SRC_ALPHA;
        outDst = GL_SRC_ALPHA;
        return;
    }
    outSrc = map(src);
    outDst = map(dst);
}

struct AttributeFormat
{
    GLint size;
    GLenum type;
    GLboolean normalized;
};

bool AttributeFormatFor(VertexType type, AttributeFormat &out)
{
    switch (type)
    {
    case VertexType::Float1: out = {1, GL_FLOAT, GL_FALSE}; return true;
    case VertexType::Float2: out = {2, GL_FLOAT, GL_FALSE}; return true;
    case VertexType::Float3: out = {3, GL_FLOAT, GL_FALSE}; return true;
    case VertexType::Float4: out = {4, GL_FLOAT, GL_FALSE}; return true;
    case VertexType::Color: out = {4, GL_UNSIGNED_BYTE, GL_TRUE}; return true; // BGRA, swizzled in the shader
    case VertexType::UByte4: out = {4, GL_UNSIGNED_BYTE, GL_FALSE}; return true;
    case VertexType::Short2: out = {2, GL_SHORT, GL_FALSE}; return true;
    case VertexType::Short4: out = {4, GL_SHORT, GL_FALSE}; return true;
    case VertexType::UByte4N: out = {4, GL_UNSIGNED_BYTE, GL_TRUE}; return true;
    case VertexType::Short2N: out = {2, GL_SHORT, GL_TRUE}; return true;
    case VertexType::Short4N: out = {4, GL_SHORT, GL_TRUE}; return true;
    case VertexType::UShort2N: out = {2, GL_UNSIGNED_SHORT, GL_TRUE}; return true;
    case VertexType::UShort4N: out = {4, GL_UNSIGNED_SHORT, GL_TRUE}; return true;
    case VertexType::UDec3: out = {4, GL_UNSIGNED_INT_2_10_10_10_REV, GL_TRUE}; return true; // as the Metal backend
    case VertexType::Dec3N: out = {4, GL_INT_2_10_10_10_REV, GL_TRUE}; return true;
    case VertexType::Float16_2: out = {2, GL_HALF_FLOAT, GL_FALSE}; return true;
    case VertexType::Float16_4: out = {4, GL_HALF_FLOAT, GL_FALSE}; return true;
    default: return false;
    }
}

const VertexElement *FindElement(const VertexLayout *layout, const ShaderSemantic &input)
{
    if (!layout)
        return nullptr;
    for (const VertexElement &candidate : layout->elements)
    {
        const bool positionMatch = input.usage == kUsagePosition && candidate.usage == kUsagePositionT;
        if ((candidate.usage == input.usage || positionMatch) && candidate.usageIndex == input.index)
            return &candidate;
    }
    return nullptr;
}

uint64_t Fnv1a(const void *data, size_t size, uint64_t hash = 1469598103934665603ull)
{
    const auto *bytes = static_cast<const uint8_t *>(data);
    for (size_t i = 0; i < size; ++i)
    {
        hash ^= bytes[i];
        hash *= 1099511628211ull;
    }
    return hash;
}

// ---------------------------------------------------------------------------
// Command records

enum class Op : uint32_t
{
    CreateTexture,
    DestroyTexture,
    UploadTexture,
    CreateBuffer,
    DestroyBuffer,
    UploadBuffer,
    DestroyShader,
    DestroyLayout,
    Draw,
    Clear,
    Blit,
    Present,
};

struct RecordHeader
{
    Op op;
    uint32_t size; // whole record, header included, 8-byte aligned
};

struct ObjectRecord
{
    void *object;
};

struct TextureUploadRecord
{
    Texture *texture;
    uint32_t face;
    uint32_t level;
    uint64_t size; // followed by the bits
};

struct BufferUploadRecord
{
    Buffer *buffer;
    uint64_t offset;
    uint64_t size; // followed by the data
    BufferUpdate update;
};

struct DrawRecord
{
    DrawState state; // constant pointers are cleared; constants follow the record
    Primitive primitive;
    uint32_t primitiveCount;
    int32_t baseVertex;
    uint32_t start;
    uint32_t vsConstants; // vec4 registers copied
    uint32_t psConstants;
    uint32_t userBytes;   // DrawUserPrimitives vertex data, after the constants
    uint32_t userStride;
    bool indexed;
    bool user;
    // Filled by the GL thread before the batch executes.
    uint32_t vsUboOffset;
    uint32_t psUboOffset;
    uint32_t userOffset;
};

struct ClearRecord
{
    DrawState state;
    uint32_t argb;
    float z;
    uint8_t stencil;
    bool color;
    bool depth;
    bool stencilClear;
};

struct BlitRecord
{
    TargetBinding source;
    TargetBinding destination;
};

struct PresentRecord
{
    TargetBinding backBuffer;
};

constexpr size_t Align8(size_t size) { return (size + 7) & ~size_t(7); }

// ---------------------------------------------------------------------------
// Programs and caches

struct ProgramKey
{
    Shader *vs;
    Shader *ps;
    uint32_t vsDepthMask;
    uint32_t bgraMask;
    uint32_t psDepthMask;
    uint32_t varyings;
    bool operator==(const ProgramKey &o) const
    {
        return vs == o.vs && ps == o.ps && vsDepthMask == o.vsDepthMask && bgraMask == o.bgraMask && psDepthMask == o.psDepthMask
            && varyings == o.varyings;
    }
};

struct ProgramKeyHash
{
    size_t operator()(const ProgramKey &k) const { return static_cast<size_t>(Fnv1a(&k, sizeof(k))); }
};

struct Program
{
    GLuint name = 0;
    bool ok = false;
    GLint vsParams = -1;
    GLint psParams = -1;
    float vsParamsValue[4] = {1e30f, 0, 0, 0};
    float psParamsValue[4] = {1e30f, 0, 0, 0};
    GLuint vsBlock = GL_INVALID_INDEX;
    GLuint psBlock = GL_INVALID_INDEX;
};

struct FramebufferKey
{
    TargetBinding color[kMaxColorTargets];
    TargetBinding depth;
    bool operator==(const FramebufferKey &o) const { return memcmp(this, &o, sizeof(*this)) == 0; }
};

struct FramebufferKeyHash
{
    size_t operator()(const FramebufferKey &k) const { return static_cast<size_t>(Fnv1a(&k, sizeof(k))); }
};

struct SamplerKeyHash
{
    size_t operator()(uint64_t k) const { return static_cast<size_t>(k ^ (k >> 29)); }
};

// Frames the engine may record ahead of the GL thread. One keeps the engine and
// the driver working in parallel without adding a second frame of input latency.
constexpr int kMaxFramesAhead = 1;
constexpr uint32_t kAttributeSlots = 17;
constexpr uint32_t kTextureUnits = 32;
constexpr size_t kQueueSoftLimit = 192u * 1024u * 1024u;

// ---------------------------------------------------------------------------
// Context

class Context
{
public:
    // ----- producer side (any thread) -----

    bool Start(void *window)
    {
        m_window = window;
        m_thread = std::thread([this] { Run(); });
        bool ok;
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_initCv.wait(lock, [this] { return m_initDone; });
            ok = m_initOk;
        }
        if (!ok)
            m_thread.join(); // Run() has returned
        return ok;
    }

    template<typename T> void Push(Op op, const T &payload, const void *extra = nullptr, size_t extraSize = 0,
                                   const void *extra2 = nullptr, size_t extra2Size = 0, const void *extra3 = nullptr, size_t extra3Size = 0)
    {
        const size_t size = Align8(sizeof(RecordHeader) + sizeof(T) + extraSize + extra2Size + extra3Size);
        std::unique_lock<std::mutex> lock(m_mutex);
        // Large uploads during loading: let the GL thread catch up rather than
        // holding an unbounded copy of the level in the queue.
        if (m_pending.size() > kQueueSoftLimit && std::this_thread::get_id() != m_thread.get_id())
            m_spaceCv.wait(lock, [this] { return m_pending.size() <= kQueueSoftLimit / 2; });
        const size_t offset = m_pending.size();
        m_pending.resize(offset + size);
        uint8_t *out = m_pending.data() + offset;
        RecordHeader header{op, static_cast<uint32_t>(size)};
        memcpy(out, &header, sizeof(header));
        out += sizeof(header);
        memcpy(out, &payload, sizeof(T));
        out += sizeof(T);
        if (extraSize)
        {
            memcpy(out, extra, extraSize);
            out += extraSize;
        }
        if (extra2Size)
        {
            memcpy(out, extra2, extra2Size);
            out += extra2Size;
        }
        if (extra3Size)
            memcpy(out, extra3, extra3Size);
        if (op == Op::Present)
            ++m_queuedPresents;
        if (m_consumerWaiting || op == Op::Present)
            m_cv.notify_one();
        if (op == Op::Present)
            m_spaceCv.wait(lock, [this] { return m_queuedPresents <= kMaxFramesAhead; });
    }

    void SetWindow(void *window)
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        m_requestedWindow = window;
        m_windowChanged = true;
        const uint64_t serial = ++m_windowSerial;
        m_cv.notify_one();
        // Android destroys the surface when surfaceDestroyed returns, so wait
        // (bounded) until the GL thread has let go of the old one.
        m_windowCv.wait_for(lock, std::chrono::seconds(3), [&] { return m_appliedWindowSerial >= serial; });
    }

    void SetShaderCache(const char *path)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_shaderCacheDir = path ? path : "";
    }

    void RequestScreenshot(const char *path)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_screenshotPath = path ? path : "";
    }

    gles::FrameStats Stats()
    {
        std::lock_guard<std::mutex> lock(m_statsMutex);
        return m_stats;
    }

    std::string Renderer()
    {
        std::lock_guard<std::mutex> lock(m_statsMutex);
        return m_rendererName;
    }

private:
    // ----- GL thread -----

    void Run()
    {
#if defined(__SWITCH__)
        KisakSwitch_SpreadThread(1); // the engine's main thread starts on core 0
#else
        pthread_setname_np(pthread_self(), "KisakGL");
#endif
        const bool ok = InitEgl() && InitGl();
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_initOk = ok;
            m_initDone = true;
        }
        m_initCv.notify_all();
        if (!ok)
            return;
        for (;;)
        {
            {
                std::unique_lock<std::mutex> lock(m_mutex);
                while (m_pending.empty() && !m_windowChanged && !m_shutdown)
                {
                    m_consumerWaiting = true;
                    m_cv.wait(lock);
                }
                m_consumerWaiting = false;
                if (m_shutdown)
                    break;
                m_pending.swap(m_working);
                m_spaceCv.notify_all();
            }
            ApplyWindowChange();
            const auto busyStart = std::chrono::steady_clock::now();
            Execute();
            m_busySeconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - busyStart).count() - m_waitSeconds;
            m_waitSeconds = 0.0;
            if (m_working.capacity() > 64u * 1024u * 1024u)
                std::vector<uint8_t>().swap(m_working);
            else
                m_working.clear();
        }
        // Shutdown(): release the window and the driver before the process
        // (or, on the Switch, the homebrew loader) takes them back.
        DestroyWindowSurface();
        eglMakeCurrent(m_display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (m_pbuffer != EGL_NO_SURFACE)
            eglDestroySurface(m_display, m_pbuffer);
        eglDestroyContext(m_display, m_context);
        eglTerminate(m_display);
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_stopped = true;
        }
        m_windowCv.notify_all();
    }

public:
    // Stops the GL thread after the batch it is executing. Engine threads that
    // keep recording afterwards are never consumed; callers stop them first or
    // do not care (process exit). Returns false if the thread did not finish in time.
    bool Shutdown(std::chrono::milliseconds timeout)
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        if (!m_initOk)
            return true;
        m_shutdown = true;
        m_cv.notify_all();
        m_spaceCv.notify_all();
        return m_windowCv.wait_for(lock, timeout, [this] { return m_stopped; });
    }

private:

    // ---------------- EGL ----------------

    bool InitEgl()
    {
#if defined(KISAK_GLES_WINDOWED)
        m_display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
#else
        // The host runner is headless: Mesa's surfaceless platform needs no display server.
        auto getPlatformDisplay = reinterpret_cast<PFNEGLGETPLATFORMDISPLAYEXTPROC>(eglGetProcAddress("eglGetPlatformDisplayEXT"));
        if (getPlatformDisplay)
            m_display = getPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, nullptr);
        if (m_display == EGL_NO_DISPLAY)
            m_display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
#endif
        if (m_display == EGL_NO_DISPLAY || !eglInitialize(m_display, nullptr, nullptr))
        {
            Log("no EGL display");
            return false;
        }
        eglBindAPI(EGL_OPENGL_ES_API);
        const EGLint configAttributes[] = {
            EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT_KHR,
#if defined(__ANDROID__)
            EGL_SURFACE_TYPE, EGL_WINDOW_BIT | EGL_PBUFFER_BIT,
#elif defined(__SWITCH__)
            EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
#else
            EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
#endif
            EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
            EGL_DEPTH_SIZE, 0, EGL_STENCIL_SIZE, 0,
            EGL_NONE,
        };
        EGLint count = 0;
        if (!eglChooseConfig(m_display, configAttributes, &m_config, 1, &count) || count < 1)
        {
            // Some drivers only list window configs with a depth buffer; any ES3 RGBA8 config will do.
            const EGLint fallback[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT_KHR, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_NONE};
            if (!eglChooseConfig(m_display, fallback, &m_config, 1, &count) || count < 1)
            {
                Log("no ES3 EGL config");
                return false;
            }
        }
        for (int minor : {2, 1, 0})
        {
            const EGLint contextAttributes[] = {EGL_CONTEXT_MAJOR_VERSION_KHR, 3, EGL_CONTEXT_MINOR_VERSION_KHR, minor, EGL_NONE};
            m_context = eglCreateContext(m_display, m_config, EGL_NO_CONTEXT, contextAttributes);
            if (m_context != EGL_NO_CONTEXT)
                break;
        }
        if (m_context == EGL_NO_CONTEXT)
        {
            Log("could not create a GLES 3 context (0x%x)", eglGetError());
            return false;
        }
        const char *extensions = eglQueryString(m_display, EGL_EXTENSIONS);
        m_surfaceless = extensions && strstr(extensions, "EGL_KHR_surfaceless_context");
        if (!m_surfaceless)
        {
            const EGLint pbufferAttributes[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
            m_pbuffer = eglCreatePbufferSurface(m_display, m_config, pbufferAttributes);
        }
        if (!MakeCurrentWithoutWindow())
        {
            Log("eglMakeCurrent failed (0x%x)", eglGetError());
            return false;
        }
        if (m_window)
            CreateWindowSurface(m_window);
        return true;
    }

    bool MakeCurrentWithoutWindow()
    {
        return eglMakeCurrent(m_display, m_pbuffer, m_pbuffer, m_context) == EGL_TRUE;
    }

    void CreateWindowSurface(void *window)
    {
#if defined(__ANDROID__)
        auto *native = static_cast<ANativeWindow *>(window);
        EGLint visual = 0;
        eglGetConfigAttrib(m_display, m_config, EGL_NATIVE_VISUAL_ID, &visual);
        ANativeWindow_setBuffersGeometry(native, 0, 0, visual);
        m_surface = eglCreateWindowSurface(m_display, m_config, native, nullptr);
        if (m_surface == EGL_NO_SURFACE)
        {
            Log("eglCreateWindowSurface failed (0x%x)", eglGetError());
            MakeCurrentWithoutWindow();
            return;
        }
        eglMakeCurrent(m_display, m_surface, m_surface, m_context);
        // Uncapped: do not wait for vertical blank. The compositor shows the
        // newest frame each refresh.
        eglSwapInterval(m_display, 0);
        eglQuerySurface(m_display, m_surface, EGL_WIDTH, &m_surfaceWidth);
        eglQuerySurface(m_display, m_surface, EGL_HEIGHT, &m_surfaceHeight);
        Log("window surface %dx%d", m_surfaceWidth, m_surfaceHeight);
#elif defined(__SWITCH__)
        // `window` is the libnx NWindow; its buffer size is set by the shell
        // (ports/switch/app/switch_main.cpp) before it is handed over.
        m_surface = eglCreateWindowSurface(m_display, m_config, static_cast<EGLNativeWindowType>(window), nullptr);
        if (m_surface == EGL_NO_SURFACE)
        {
            Log("eglCreateWindowSurface failed (0x%x)", eglGetError());
            MakeCurrentWithoutWindow();
            return;
        }
        eglMakeCurrent(m_display, m_surface, m_surface, m_context);
        // Uncapped, as on Android; the display still shows whole frames.
        eglSwapInterval(m_display, 0);
        QueryWindowSize(m_surfaceWidth, m_surfaceHeight);
        Log("window surface %dx%d", m_surfaceWidth, m_surfaceHeight);
#else
        (void)window; // headless host runner: presents go to the offscreen target
#endif
    }

    // Size of the window surface. Mesa's Switch platform reports 0x0 until it
    // has allocated the buffers, so there the window's own size stands in.
    void QueryWindowSize(EGLint &width, EGLint &height)
    {
        width = height = 0;
        eglQuerySurface(m_display, m_surface, EGL_WIDTH, &width);
        eglQuerySurface(m_display, m_surface, EGL_HEIGHT, &height);
#if defined(__SWITCH__)
        if ((width <= 0 || height <= 0) && m_window)
        {
            uint32_t w = 0, h = 0;
            if (nwindowGetDimensions(static_cast<NWindow *>(m_window), &w, &h) == 0 && w && h)
            {
                width = static_cast<EGLint>(w);
                height = static_cast<EGLint>(h);
            }
        }
#endif
    }

    void DestroyWindowSurface()
    {
        if (m_surface != EGL_NO_SURFACE)
        {
            MakeCurrentWithoutWindow();
            eglDestroySurface(m_display, m_surface);
            m_surface = EGL_NO_SURFACE;
        }
    }

    void ApplyWindowChange()
    {
        void *window;
        uint64_t serial;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (!m_windowChanged)
                return;
            m_windowChanged = false;
            window = m_requestedWindow;
            serial = m_windowSerial;
        }
        DestroyWindowSurface();
        m_window = window;
        if (window)
            CreateWindowSurface(window);
        m_boundFramebuffer = ~0u;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_appliedWindowSerial = serial;
        }
        m_windowCv.notify_all();
    }

    bool WaitForWindow()
    {
#if defined(KISAK_GLES_WINDOWED)
        while (m_surface == EGL_NO_SURFACE)
        {
            {
                std::unique_lock<std::mutex> lock(m_mutex);
                if (!m_windowChanged)
                {
                    m_consumerWaiting = false;
                    m_cv.wait_for(lock, std::chrono::milliseconds(250));
                }
            }
            ApplyWindowChange();
        }
#endif
        return true;
    }

    // ---------------- GL setup ----------------

    bool HasExtension(const char *name) const { return m_extensions.count(name) != 0; }

    bool InitGl()
    {
        GLint majorVersion = 3, minorVersion = 0;
        glGetIntegerv(GL_MAJOR_VERSION, &majorVersion);
        glGetIntegerv(GL_MINOR_VERSION, &minorVersion);
        GLint extensionCount = 0;
        glGetIntegerv(GL_NUM_EXTENSIONS, &extensionCount);
        for (GLint i = 0; i < extensionCount; ++i)
            if (const auto *name = reinterpret_cast<const char *>(glGetStringi(GL_EXTENSIONS, static_cast<GLuint>(i))))
                m_extensions.insert(name);
        const bool es32 = majorVersion > 3 || (majorVersion == 3 && minorVersion >= 2);
        const char *forceDecode = getenv("KISAK_DECODE_DXT");
        m_s3tc = (HasExtension("GL_EXT_texture_compression_s3tc") || HasExtension("GL_NV_texture_compression_s3tc"))
              && !(forceDecode && forceDecode[0] == '1');
        m_anisotropy = HasExtension("GL_EXT_texture_filter_anisotropic");
        if (m_anisotropy)
            glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT, &m_maxAnisotropy);
        m_borderClamp = es32 || HasExtension("GL_EXT_texture_border_clamp") || HasExtension("GL_OES_texture_border_clamp");
        m_mirrorClamp = HasExtension("GL_EXT_texture_mirror_clamp_to_edge");
        m_floatLinear = HasExtension("GL_OES_texture_float_linear");
        m_colorBufferFloat = es32 || HasExtension("GL_EXT_color_buffer_float");
        m_colorBufferHalfFloat = m_colorBufferFloat || HasExtension("GL_EXT_color_buffer_half_float");
        m_programBinary = true;
        GLint binaryFormats = 0;
        glGetIntegerv(GL_NUM_PROGRAM_BINARY_FORMATS, &binaryFormats);
        m_programBinary = binaryFormats > 0;
        if (es32)
            m_drawElementsBaseVertex = reinterpret_cast<DrawElementsBaseVertexFn>(eglGetProcAddress("glDrawElementsBaseVertex"));
        if (!m_drawElementsBaseVertex && HasExtension("GL_OES_draw_elements_base_vertex"))
            m_drawElementsBaseVertex = reinterpret_cast<DrawElementsBaseVertexFn>(eglGetProcAddress("glDrawElementsBaseVertexOES"));
        if (!m_drawElementsBaseVertex && HasExtension("GL_EXT_draw_elements_base_vertex"))
            m_drawElementsBaseVertex = reinterpret_cast<DrawElementsBaseVertexFn>(eglGetProcAddress("glDrawElementsBaseVertexEXT"));
        GLint maxAttributes = 16;
        glGetIntegerv(GL_MAX_VERTEX_ATTRIBS, &maxAttributes);
        m_attributeSlots = static_cast<uint32_t>(std::clamp<GLint>(maxAttributes, 1, kAttributeSlots));
        GLint uboAlignment = 256;
        glGetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &uboAlignment);
        m_uboAlignment = static_cast<uint32_t>(std::max(uboAlignment, 16));
        const char *debug = getenv("KISAK_GL_DEBUG");
        m_debug = debug && debug[0] == '1';
        const char *quality = getenv("KISAK_TEXTURE_QUALITY");
        m_highQualityTextures = quality && strcmp(quality, "high") == 0;
#if !defined(__ANDROID__)
        const char *skip = getenv("KISAK_GL_SKIP_DRAWS");
        m_skipDraws = skip && skip[0] == '1';
        if (m_skipDraws)
            Log("KISAK_GL_SKIP_DRAWS: draws and clears are not rasterized (CPU profiling)");
#endif

        const auto *renderer = reinterpret_cast<const char *>(glGetString(GL_RENDERER));
        const auto *version = reinterpret_cast<const char *>(glGetString(GL_VERSION));
        {
            std::lock_guard<std::mutex> lock(m_statsMutex);
            m_rendererName = std::string(renderer ? renderer : "?") + " / " + (version ? version : "?");
        }
        Log("%s (S3TC %s, base vertex %s, aniso %s, border clamp %s, float RT %s, program cache %s)", m_rendererName.c_str(),
            m_s3tc ? "native" : "decoded", m_drawElementsBaseVertex ? "yes" : "emulated", m_anisotropy ? "yes" : "no",
            m_borderClamp ? "yes" : "no", m_colorBufferFloat ? "yes" : m_colorBufferHalfFloat ? "half" : "no",
            m_programBinary ? "yes" : "no");

        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glGenVertexArrays(1, &m_mainVao);
        glGenVertexArrays(1, &m_blitVao);
        glBindVertexArray(m_mainVao);
        glFrontFace(GL_CCW);

        // Dummy textures for samplers with nothing (or the wrong kind) bound.
        const uint8_t black[4] = {0, 0, 0, 255};
        m_dummy2D = MakeDummy(GL_TEXTURE_2D, black);
        m_dummyCube = MakeDummy(GL_TEXTURE_CUBE_MAP, black);
        m_dummy3D = MakeDummy(GL_TEXTURE_3D, black);
        glGenTextures(1, &m_dummyDepth);
        glBindTexture(GL_TEXTURE_2D, m_dummyDepth);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_DEPTH_COMPONENT16, 1, 1);
        const uint16_t far = 0xFFFF; // an unbound shadow map reads as fully lit
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_DEPTH_COMPONENT, GL_UNSIGNED_SHORT, &far);
        glBindTexture(GL_TEXTURE_2D, 0);

        if (!BuildBlitProgram())
            return false;
        glGenSamplers(1, &m_linearClampSampler);
        glSamplerParameteri(m_linearClampSampler, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glSamplerParameteri(m_linearClampSampler, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glSamplerParameteri(m_linearClampSampler, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glSamplerParameteri(m_linearClampSampler, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        InvalidateState();
        return true;
    }

    GLuint MakeDummy(GLenum target, const uint8_t *pixel)
    {
        GLuint name = 0;
        glGenTextures(1, &name);
        glBindTexture(target, name);
        if (target == GL_TEXTURE_3D)
        {
            glTexStorage3D(target, 1, GL_RGBA8, 1, 1, 1);
            glTexSubImage3D(target, 0, 0, 0, 0, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
        }
        else
        {
            glTexStorage2D(target, 1, GL_RGBA8, 1, 1);
            if (target == GL_TEXTURE_CUBE_MAP)
                for (int face = 0; face < 6; ++face)
                    glTexSubImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + face, 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
            else
                glTexSubImage2D(target, 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
        }
        glBindTexture(target, 0);
        return name;
    }

    GLuint CompileShaderObject(GLenum stage, const std::string &source, std::string &log)
    {
        GLuint shader = glCreateShader(stage);
        const char *text = source.c_str();
        glShaderSource(shader, 1, &text, nullptr);
        glCompileShader(shader);
        GLint ok = 0;
        glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
        if (!ok)
        {
            char info[4096] = {};
            glGetShaderInfoLog(shader, sizeof(info), nullptr, info);
            log = info;
            glDeleteShader(shader);
            return 0;
        }
        return shader;
    }

    bool BuildBlitProgram()
    {
        static const char *vs = R"(#version 300 es
uniform float flipY;
out vec2 uv;
void main()
{
    vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
    uv = p;
    // flipY 0: texture row 0 lands on framebuffer row 0 (render target to render target).
    // flipY 1: texture row 0 lands at the top of the window (present).
    float y = mix(p.y * 2.0 - 1.0, 1.0 - p.y * 2.0, flipY);
    gl_Position = vec4(p.x * 2.0 - 1.0, y, 0.0, 1.0);
}
)";
        static const char *fs = R"(#version 300 es
precision mediump float;
uniform sampler2D source;
in vec2 uv;
out vec4 color;
void main() { color = texture(source, uv); }
)";
        std::string log;
        GLuint v = CompileShaderObject(GL_VERTEX_SHADER, vs, log);
        GLuint f = v ? CompileShaderObject(GL_FRAGMENT_SHADER, fs, log) : 0;
        if (!v || !f)
        {
            Log("blit shader failed: %s", log.c_str());
            return false;
        }
        m_blitProgram = glCreateProgram();
        glAttachShader(m_blitProgram, v);
        glAttachShader(m_blitProgram, f);
        glLinkProgram(m_blitProgram);
        glDeleteShader(v);
        glDeleteShader(f);
        GLint ok = 0;
        glGetProgramiv(m_blitProgram, GL_LINK_STATUS, &ok);
        if (!ok)
        {
            Log("blit program failed to link");
            return false;
        }
        m_blitFlipLocation = glGetUniformLocation(m_blitProgram, "flipY");
        glUseProgram(m_blitProgram);
        glUniform1i(glGetUniformLocation(m_blitProgram, "source"), 0);
        glUseProgram(0);
        return true;
    }

    // ---------------- State cache ----------------

    struct AttributeState
    {
        bool enabled = false;
        GLuint buffer = 0;
        AttributeFormat format{0, 0, GL_FALSE};
        GLsizei stride = 0;
        uintptr_t offset = 0;
        bool constantDefault = false;
    };

    void InvalidateState()
    {
        m_boundProgram = ~0u;
        m_boundFramebuffer = ~0u;
        m_blend = -1;
        m_blendKey = ~0ull;
        m_colorMask = 0xFF;
        m_depthTest = -1;
        m_depthFunc = 0;
        m_depthMask = -1;
        m_stencilTest = -1;
        m_stencilKey = ~0ull;
        m_stencilWriteMask = -1;
        m_cull = -1;
        m_cullFace = 0;
        m_polygonOffset = -1;
        m_offsetFactor = m_offsetUnits = 1e30f;
        m_scissor = -1;
        m_scissorRect[0] = m_scissorRect[1] = m_scissorRect[2] = m_scissorRect[3] = -1;
        m_viewportRect[0] = m_viewportRect[1] = m_viewportRect[2] = m_viewportRect[3] = -1;
        m_depthRange[0] = m_depthRange[1] = -1.0f;
        m_arrayBuffer = ~0u;
        m_elementBuffer = ~0u;
        for (auto &attribute : m_attributes)
            attribute = AttributeState{};
        for (GLuint unit = 0; unit < kTextureUnits; ++unit)
        {
            for (auto &bound : m_boundTextures[unit])
                bound = ~0u;
            m_boundSamplers[unit] = ~0u;
        }
        m_activeUnit = ~0u;
        for (int i = 0; i < 2; ++i)
        {
            m_uboBuffer[i] = ~0u;
            m_uboOffset[i] = -1;
            m_uboSize[i] = -1;
        }
        // Disable every attribute array in the main VAO so cached "disabled" is true.
        glBindVertexArray(m_mainVao);
        for (GLuint slot = 0; slot < m_attributeSlots; ++slot)
            glDisableVertexAttribArray(slot);
    }

    void UseProgram(GLuint program)
    {
        if (m_boundProgram != program)
        {
            glUseProgram(program);
            m_boundProgram = program;
        }
    }

    void BindArrayBuffer(GLuint buffer)
    {
        if (m_arrayBuffer != buffer)
        {
            glBindBuffer(GL_ARRAY_BUFFER, buffer);
            m_arrayBuffer = buffer;
        }
    }

    void BindElementBuffer(GLuint buffer)
    {
        if (m_elementBuffer != buffer)
        {
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffer);
            m_elementBuffer = buffer;
        }
    }

    void ActiveUnit(GLuint unit)
    {
        if (m_activeUnit != unit)
        {
            glActiveTexture(GL_TEXTURE0 + unit);
            m_activeUnit = unit;
        }
    }

    void BindTexture(GLuint unit, GLenum target, GLuint name)
    {
        const int index = target == GL_TEXTURE_CUBE_MAP ? 1 : target == GL_TEXTURE_3D ? 2 : 0;
        if (m_boundTextures[unit][index] != name)
        {
            ActiveUnit(unit);
            glBindTexture(target, name);
            m_boundTextures[unit][index] = name;
        }
    }

    void BindSampler(GLuint unit, GLuint sampler)
    {
        if (m_boundSamplers[unit] != sampler)
        {
            glBindSampler(unit, sampler);
            m_boundSamplers[unit] = sampler;
        }
    }

    void SetEnabled(GLenum cap, int &cached, bool enabled)
    {
        if (cached != static_cast<int>(enabled))
        {
            if (enabled)
                glEnable(cap);
            else
                glDisable(cap);
            cached = enabled;
        }
    }

    void SetColorMask(uint8_t mask)
    {
        if (m_colorMask != mask)
        {
            glColorMask((mask & 1) != 0, (mask & 2) != 0, (mask & 4) != 0, (mask & 8) != 0);
            m_colorMask = mask;
        }
    }

    void SetDepthMask(bool write)
    {
        if (m_depthMask != static_cast<int>(write))
        {
            glDepthMask(write ? GL_TRUE : GL_FALSE);
            m_depthMask = write;
        }
    }

    void SetStencilWriteMask(uint8_t mask)
    {
        if (m_stencilWriteMask != mask)
        {
            glStencilMask(mask);
            m_stencilWriteMask = mask;
        }
    }

    void SetViewport(GLint x, GLint y, GLint w, GLint h)
    {
        if (m_viewportRect[0] != x || m_viewportRect[1] != y || m_viewportRect[2] != w || m_viewportRect[3] != h)
        {
            glViewport(x, y, w, h);
            m_viewportRect[0] = x;
            m_viewportRect[1] = y;
            m_viewportRect[2] = w;
            m_viewportRect[3] = h;
        }
    }

    // ---------------- Textures ----------------

    void ExecuteCreateTexture(Texture *t)
    {
        const TextureDesc &desc = t->desc;
        const bool rt = desc.renderTarget;
        GLenum internal = 0, format = 0, type = GL_UNSIGNED_BYTE;
        GLint swizzle[4] = {GL_RED, GL_GREEN, GL_BLUE, GL_ALPHA};
        uint32_t bpp = 4;
        switch (desc.format)
        {
        case Format::BGRA8:
        case Format::BGRX8:
            internal = GL_RGBA8;
            format = GL_RGBA;
            if (rt)
                t->swapRedBlue = true; // logical channel order in render targets
            else
            {
                swizzle[0] = GL_BLUE;  // BGRA bytes stored as-is, swapped on sampling
                swizzle[2] = GL_RED;
            }
            if (desc.format == Format::BGRX8)
            {
                swizzle[3] = GL_ONE;
                t->noAlpha = true;
            }
            break;
        case Format::RGBA8:
        case Format::RGBX8:
            internal = GL_RGBA8;
            format = GL_RGBA;
            if (desc.format == Format::RGBX8)
            {
                swizzle[3] = GL_ONE;
                t->noAlpha = true;
            }
            break;
        case Format::L8:
            internal = GL_R8;
            format = GL_RED;
            bpp = 1;
            swizzle[1] = swizzle[2] = GL_RED;
            swizzle[3] = GL_ONE;
            break;
        case Format::A8:
            internal = GL_R8;
            format = GL_RED;
            bpp = 1;
            swizzle[0] = swizzle[1] = swizzle[2] = GL_ZERO;
            swizzle[3] = GL_RED;
            break;
        case Format::A8L8:
            internal = GL_RG8;
            format = GL_RG;
            bpp = 2;
            swizzle[1] = swizzle[2] = GL_RED;
            swizzle[3] = GL_GREEN;
            break;
        case Format::R5G6B5:
        case Format::X1R5G5B5:
        case Format::A1R5G5B5:
        case Format::A4R4G4B4:
            internal = GL_RGBA8;
            format = GL_RGBA;
            t->expand16 = true;
            break;
        case Format::R16F:
            internal = GL_R16F;
            format = GL_RED;
            type = GL_HALF_FLOAT;
            bpp = 2;
            swizzle[1] = swizzle[2] = swizzle[3] = GL_ONE;
            break;
        case Format::R32F:
            internal = GL_R32F;
            format = GL_RED;
            type = GL_FLOAT;
            bpp = 4;
            swizzle[1] = swizzle[2] = swizzle[3] = GL_ONE;
            t->float32 = true;
            break;
        case Format::RG16F:
            internal = GL_RG16F;
            format = GL_RG;
            type = GL_HALF_FLOAT;
            bpp = 4;
            swizzle[2] = swizzle[3] = GL_ONE;
            break;
        case Format::RGBA16F:
            internal = GL_RGBA16F;
            format = GL_RGBA;
            type = GL_HALF_FLOAT;
            bpp = 8;
            break;
        case Format::RGBA32F:
            internal = GL_RGBA32F;
            format = GL_RGBA;
            type = GL_FLOAT;
            bpp = 16;
            t->float32 = true;
            break;
        case Format::DXT1:
        case Format::DXT3:
        case Format::DXT5:
            if (m_s3tc && desc.kind != TextureKind::Volume)
            {
                internal = desc.format == Format::DXT1 ? GL_COMPRESSED_RGBA_S3TC_DXT1_EXT
                         : desc.format == Format::DXT3 ? GL_COMPRESSED_RGBA_S3TC_DXT3_EXT
                                                       : GL_COMPRESSED_RGBA_S3TC_DXT5_EXT;
                t->compressed = true;
            }
            else
            {
                internal = GL_RGBA8;
                format = GL_RGBA;
                t->decodeDxt = true;
                // Opaque DXT1 holds 5:6:5 colours; RGB565 halves memory and bandwidth
                // against RGBA8 on GPUs without S3TC. Chosen once the data is seen.
                t->deferredStorage = desc.format == Format::DXT1 && desc.kind != TextureKind::Volume && !m_highQualityTextures;
            }
            break;
        case Format::D24S8:
            internal = GL_DEPTH24_STENCIL8;
            t->depth = t->stencil = true;
            break;
        case Format::D16:
            internal = GL_DEPTH_COMPONENT16;
            t->depth = true;
            break;
        case Format::D32F:
            internal = GL_DEPTH_COMPONENT32F;
            t->depth = true;
            break;
        default:
            LogOnce("unsupported texture format " + std::to_string(static_cast<int>(desc.format)));
            return;
        }
        if (rt && !t->depth)
        {
            // Fall back to RGBA8 where float colour attachments are not renderable.
            const bool half = internal == GL_R16F || internal == GL_RG16F || internal == GL_RGBA16F;
            const bool full = internal == GL_R32F || internal == GL_RGBA32F;
            if ((half && !m_colorBufferHalfFloat) || (full && !m_colorBufferFloat))
            {
                LogOnce("float render target format " + std::to_string(static_cast<int>(desc.format)) + " stored as RGBA8");
                internal = GL_RGBA8;
                format = GL_RGBA;
                type = GL_UNSIGNED_BYTE;
                t->float32 = false;
            }
        }
        t->internalFormat = internal;
        t->uploadFormat = format;
        t->uploadType = type;
        t->bytesPerPixel = bpp;
        t->target = desc.kind == TextureKind::Cube ? GL_TEXTURE_CUBE_MAP : desc.kind == TextureKind::Volume ? GL_TEXTURE_3D : GL_TEXTURE_2D;
        const uint32_t width = std::max<uint32_t>(desc.width, 1);
        const uint32_t height = desc.kind == TextureKind::Cube ? width : std::max<uint32_t>(desc.height, 1);
        const uint32_t depth = desc.kind == TextureKind::Volume ? std::max<uint32_t>(desc.depth, 1) : 1;
        t->levels = std::clamp<uint32_t>(desc.levels, 1, MaxLevels(width, height, depth));

        for (int i = 0; i < 8 && glGetError() != GL_NO_ERROR; ++i)
        {
        }
        glGenTextures(1, &t->name);
        ActiveUnit(0);
        glBindTexture(t->target, t->name);
        m_boundTextures[0][t->target == GL_TEXTURE_CUBE_MAP ? 1 : t->target == GL_TEXTURE_3D ? 2 : 0] = t->name;
        if (t->target == GL_TEXTURE_3D)
            glTexStorage3D(t->target, static_cast<GLsizei>(t->levels), internal, width, height, depth);
        else if (!t->deferredStorage)
            glTexStorage2D(t->target, static_cast<GLsizei>(t->levels), internal, width, height);
        t->appliedMaxLevel = static_cast<int32_t>(t->levels - 1);
        if (!t->depth)
        {
            glTexParameteri(t->target, GL_TEXTURE_SWIZZLE_R, swizzle[0]);
            glTexParameteri(t->target, GL_TEXTURE_SWIZZLE_G, swizzle[1]);
            glTexParameteri(t->target, GL_TEXTURE_SWIZZLE_B, swizzle[2]);
            glTexParameteri(t->target, GL_TEXTURE_SWIZZLE_A, swizzle[3]);
        }
        glTexParameteri(t->target, GL_TEXTURE_MAX_LEVEL, static_cast<GLint>(t->levels - 1));
        const GLenum error = glGetError();
        if (error != GL_NO_ERROR)
        {
            LogOnce("texture creation failed for format " + std::to_string(static_cast<int>(desc.format)) + " (GL error "
                    + std::to_string(error) + ")");
            glDeleteTextures(1, &t->name);
            t->name = 0;
            m_boundTextures[0][0] = m_boundTextures[0][1] = m_boundTextures[0][2] = ~0u;
            return;
        }
        if (rt || t->depth)
            ClearNewTarget(t);
    }

    // New render targets start as transparent black (depth 1, stencil 0), as the
    // zeroed allocations of Metal and Windows drivers do. Mali and Adreno hand out
    // stale memory, which showed up as coloured blocks wherever the engine read a
    // target before covering it.
    void ClearNewTarget(Texture *t)
    {
        if (t->target == GL_TEXTURE_3D)
            return;
        GLuint fbo = 0;
        glGenFramebuffers(1, &fbo);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo);
        m_boundFramebuffer = ~0u;
        SetEnabled(GL_SCISSOR_TEST, m_scissor, false);
        SetColorMask(0xF);
        SetDepthMask(true);
        SetStencilWriteMask(0xFF);
        const GLenum attachment = !t->depth ? GL_COLOR_ATTACHMENT0 : t->stencil ? GL_DEPTH_STENCIL_ATTACHMENT : GL_DEPTH_ATTACHMENT;
        const int faces = t->target == GL_TEXTURE_CUBE_MAP ? 6 : 1;
        glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
        glClearDepthf(1.0f);
        glClearStencil(0);
        for (uint32_t level = 0; level < t->levels; ++level)
            for (int face = 0; face < faces; ++face)
            {
                const GLenum target = faces == 6 ? GL_TEXTURE_CUBE_MAP_POSITIVE_X + face : GL_TEXTURE_2D;
                glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, attachment, target, t->name, static_cast<GLint>(level));
                glClear(!t->depth ? GL_COLOR_BUFFER_BIT : t->stencil ? GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT : GL_DEPTH_BUFFER_BIT);
            }
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
        glDeleteFramebuffers(1, &fbo);
    }

    void ExecuteDestroyTexture(Texture *t)
    {
        if (t->name)
        {
            for (auto it = m_framebuffers.begin(); it != m_framebuffers.end();)
            {
                bool uses = it->first.depth.texture == t;
                for (const TargetBinding &color : it->first.color)
                    uses |= color.texture == t;
                if (uses)
                {
                    if (m_boundFramebuffer == it->second)
                        m_boundFramebuffer = ~0u;
                    glDeleteFramebuffers(1, &it->second);
                    it = m_framebuffers.erase(it);
                }
                else
                    ++it;
            }
            glDeleteTextures(1, &t->name);
            for (auto &unit : m_boundTextures)
                for (GLuint &bound : unit)
                    if (bound == t->name)
                        bound = ~0u;
        }
        delete t;
    }

    void ExecuteUploadTexture(const TextureUploadRecord &r, const uint8_t *bits)
    {
        Texture *t = r.texture;
        if (!t->name || t->depth || r.level >= t->levels)
            return;
        const TextureDesc &desc = t->desc;
        const uint32_t width = LevelSize(desc.width, r.level);
        const uint32_t height = desc.kind == TextureKind::Cube ? width : LevelSize(desc.height, r.level);
        const uint32_t depth = desc.kind == TextureKind::Volume ? LevelSize(desc.depth, r.level) : 1;
        const size_t size = static_cast<size_t>(r.size);
        const GLenum target = desc.kind == TextureKind::Cube ? GL_TEXTURE_CUBE_MAP_POSITIVE_X + std::min<uint32_t>(r.face, 5) : t->target;

        const uint8_t *data = bits;
        GLenum format = t->uploadFormat, type = t->uploadType;
        if (t->compressed)
        {
            const size_t blockBytes = desc.format == Format::DXT1 ? 8 : 16;
            const size_t expected = static_cast<size_t>((width + 3) / 4) * ((height + 3) / 4) * blockBytes;
            if (size < expected)
                return;
            ActiveUnit(0);
            BindTexture(0, t->target, t->name);
            glCompressedTexSubImage2D(target, static_cast<GLint>(r.level), 0, 0, width, height, t->internalFormat,
                                      static_cast<GLsizei>(expected), data);
            NoteUpload(t, r.face, r.level);
            return;
        }
        if (t->decodeDxt)
        {
            if (depth != 1)
            {
                LogOnce("DXT volume textures are not supported");
                return;
            }
            const auto kind = desc.format == Format::DXT1 ? gles::DxtKind::DXT1 : desc.format == Format::DXT3 ? gles::DxtKind::DXT3
                                                                                                              : gles::DxtKind::DXT5;
            if (t->deferredStorage)
            {
                t->rgb565 = !gles::Dxt1UsesAlpha(bits, size, width, height);
                t->internalFormat = t->rgb565 ? GL_RGB565 : GL_RGBA8;
                const uint32_t baseWidth = std::max<uint32_t>(desc.width, 1);
                const uint32_t baseHeight = desc.kind == TextureKind::Cube ? baseWidth : std::max<uint32_t>(desc.height, 1);
                BindTexture(0, t->target, t->name);
                ActiveUnit(0);
                glTexStorage2D(t->target, static_cast<GLsizei>(t->levels), t->internalFormat, baseWidth, baseHeight);
                t->deferredStorage = false;
            }
            gles::DecodeDxt(kind, bits, size, width, height, m_convert);
            if (t->rgb565)
            {
                gles::PackRgb565(m_convert, m_convert565);
                data = reinterpret_cast<const uint8_t *>(m_convert565.data());
                format = GL_RGB;
                type = GL_UNSIGNED_SHORT_5_6_5;
            }
            else
            {
                data = m_convert.data();
                format = GL_RGBA;
                type = GL_UNSIGNED_BYTE;
            }
        }
        else if (t->expand16)
        {
            const auto kind = desc.format == Format::R5G6B5     ? gles::Packed16::R5G6B5
                            : desc.format == Format::X1R5G5B5   ? gles::Packed16::X1R5G5B5
                            : desc.format == Format::A1R5G5B5   ? gles::Packed16::A1R5G5B5
                                                                : gles::Packed16::A4R4G4B4;
            const size_t texels = static_cast<size_t>(width) * height * depth;
            if (size < texels * 2)
                return;
            gles::Expand16Bit(kind, bits, size, texels, m_convert);
            data = m_convert.data();
        }
        else
        {
            const size_t expected = static_cast<size_t>(width) * height * depth * t->bytesPerPixel;
            if (size < expected)
                return;
            if (t->swapRedBlue)
            {
                m_convert.assign(bits, bits + expected);
                for (size_t i = 0; i + 3 < expected; i += 4)
                    std::swap(m_convert[i], m_convert[i + 2]);
                data = m_convert.data();
            }
        }
        BindTexture(0, t->target, t->name);
        ActiveUnit(0);
        if (t->target == GL_TEXTURE_3D)
            glTexSubImage3D(target, static_cast<GLint>(r.level), 0, 0, 0, width, height, depth, format, type, data);
        else
            glTexSubImage2D(target, static_cast<GLint>(r.level), 0, 0, width, height, format, type, data);
        NoteUpload(t, r.face, r.level);
    }

    static void NoteUpload(Texture *t, uint32_t face, uint32_t level)
    {
        t->uploadedLevels[std::min<uint32_t>(face, 5)] |= 1u << std::min<uint32_t>(level, 31);
        t->uploadsChanged = true;
    }

    // Limits sampling to the mip levels uploaded so far; returns false when none is.
    bool PrepareSampledLevels(Texture *t, GLuint unit)
    {
        if (t->desc.renderTarget)
            return true; // drawn into by the GPU and cleared at creation
        if (t->uploadsChanged)
        {
            const int faces = t->target == GL_TEXTURE_CUBE_MAP ? 6 : 1;
            uint32_t ready = t->levels;
            for (int face = 0; face < faces; ++face)
            {
                uint32_t complete = 0;
                while (complete < t->levels && ((t->uploadedLevels[face] >> complete) & 1))
                    ++complete;
                ready = std::min(ready, complete);
            }
            t->readyLevels = ready;
            t->uploadsChanged = false;
        }
        if (!t->readyLevels)
            return false;
        const int32_t maxLevel = static_cast<int32_t>(t->readyLevels) - 1;
        if (maxLevel != t->appliedMaxLevel)
        {
            BindTexture(unit, t->target, t->name);
            ActiveUnit(unit);
            glTexParameteri(t->target, GL_TEXTURE_MAX_LEVEL, maxLevel);
            t->appliedMaxLevel = maxLevel;
        }
        return true;
    }

    // ---------------- Buffers ----------------

    void ExecuteCreateBuffer(Buffer *b)
    {
        glGenBuffers(1, &b->name);
        BindArrayBuffer(b->name);
        glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(b->length), nullptr, GL_STATIC_DRAW);
    }

    void ForgetBufferName(GLuint name)
    {
        if (m_arrayBuffer == name)
            m_arrayBuffer = ~0u;
        if (m_elementBuffer == name)
            m_elementBuffer = ~0u;
        for (auto &attribute : m_attributes)
            if (attribute.buffer == name)
                attribute = AttributeState{attribute.enabled};
        glDeleteBuffers(1, &name);
    }

    void ExecuteDestroyBuffer(Buffer *b)
    {
        if (b->name)
            ForgetBufferName(b->name);
        for (const Buffer::Retired &retired : b->retired)
        {
            glDeleteSync(retired.fence);
            ForgetBufferName(retired.name);
        }
        delete b;
    }

    static bool Signaled(GLsync fence)
    {
        const GLenum status = glClientWaitSync(fence, 0, 0);
        return status == GL_ALREADY_SIGNALED || status == GL_CONDITION_SATISFIED;
    }

    // DISCARD: switch the buffer to storage no pending draw reads. Orphaning with
    // glBufferData would make the driver allocate (and often clear) the whole
    // buffer on every discard; recycling fenced storage avoids that churn.
    void RenameBuffer(Buffer *b)
    {
        // Rings discard on every wrap, often several times before drawing from the
        // new contents. Storage no draw has read since it was handed out is safe to
        // overwrite as is.
        if (!b->usedByDraw)
            return;
        // Keep more copies of small buffers: rings can wrap many times per frame.
        const size_t poolLimit = std::clamp<size_t>((48u << 20) / std::max<size_t>(b->length, 1), 8, 128);
        GLuint next = 0;
        if (!b->retired.empty() && Signaled(b->retired.front().fence))
        {
            next = b->retired.front().name;
            glDeleteSync(b->retired.front().fence);
            b->retired.erase(b->retired.begin());
        }
        else if (b->retired.size() >= poolLimit)
        {
            // Discarded faster than the GPU drains: wait for the oldest instead of growing without bound.
            glClientWaitSync(b->retired.front().fence, GL_SYNC_FLUSH_COMMANDS_BIT, 1000000000ull);
            next = b->retired.front().name;
            glDeleteSync(b->retired.front().fence);
            b->retired.erase(b->retired.begin());
        }
        b->retired.push_back({b->name, glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0)});
        if (!next)
        {
            glGenBuffers(1, &next);
            BindArrayBuffer(next);
            glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(b->length), nullptr, GL_STREAM_DRAW);
        }
        b->name = next;
        b->streaming = true;
        b->usedByDraw = false;
    }

    void ExecuteUploadBuffer(const BufferUploadRecord &r, const uint8_t *data)
    {
        Buffer *b = r.buffer;
        if (!b->name || r.offset >= b->length)
            return;
        const size_t size = std::min<size_t>(static_cast<size_t>(r.size), b->length - static_cast<size_t>(r.offset));
        if (!size)
            return;
        if (r.update == BufferUpdate::Discard)
            RenameBuffer(b); // draws already issued keep reading the old storage
        BindArrayBuffer(b->name);
        if (r.update != BufferUpdate::Preserve)
        {
            // NOOVERWRITE (and recycled DISCARD storage) promises no pending draw reads
            // this range; an unsynchronized map avoids the driver copying or stalling.
            void *mapped = glMapBufferRange(GL_ARRAY_BUFFER, static_cast<GLintptr>(r.offset), static_cast<GLsizeiptr>(size),
                                            GL_MAP_WRITE_BIT | GL_MAP_UNSYNCHRONIZED_BIT | GL_MAP_INVALIDATE_RANGE_BIT);
            if (mapped)
            {
                memcpy(mapped, data, size);
                glUnmapBuffer(GL_ARRAY_BUFFER);
                return;
            }
        }
        glBufferSubData(GL_ARRAY_BUFFER, static_cast<GLintptr>(r.offset), static_cast<GLsizeiptr>(size), data);
    }

    // ---------------- Shaders and programs ----------------

    void ExecuteDestroyShader(Shader *shader)
    {
        for (auto it = m_programs.begin(); it != m_programs.end();)
        {
            if (it->first.vs == shader || it->first.ps == shader)
            {
                if (it->second.name)
                {
                    if (m_boundProgram == it->second.name)
                        m_boundProgram = ~0u;
                    glDeleteProgram(it->second.name);
                }
                it = m_programs.erase(it);
            }
            else
                ++it;
        }
        for (auto &[key, object] : shader->objects)
            glDeleteShader(object);
        delete shader;
    }

    GLuint ShaderObject(Shader *shader, const GlslOptions &options, std::string *sourceOut)
    {
        const uint64_t key = Fnv1a(&options, sizeof(options));
        GlslShader translated;
        if (!kisak::gles::TranslateShader(shader->tokens.data(), shader->tokens.size(), options, translated))
        {
            LogOnce("shader translation failed: " + translated.error);
            shader->failed.insert(key);
            return 0;
        }
        if (sourceOut)
            *sourceOut = translated.source;
        auto found = shader->objects.find(key);
        if (found != shader->objects.end())
            return found->second;
        if (shader->failed.count(key))
            return 0;
        std::string log;
        GLuint object = CompileShaderObject(shader->base.pixel ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER, translated.source, log);
        if (!object)
        {
            LogOnce("shader compile failed: " + log);
            DumpFailedSource(translated.source, log);
            shader->failed.insert(key);
            return 0;
        }
        shader->objects[key] = object;
        return object;
    }

    void DumpFailedSource(const std::string &source, const std::string &log)
    {
        static int dumps = 0;
        if (dumps >= 8)
            return;
        std::string directory;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            directory = m_shaderCacheDir;
        }
        if (directory.empty())
            return;
        const std::string path = directory + "/failed_" + std::to_string(dumps++) + ".glsl";
        if (FILE *file = fopen(path.c_str(), "w"))
        {
            fprintf(file, "/*\n%s\n*/\n%s", log.c_str(), source.c_str());
            fclose(file);
        }
    }

    void SetupProgram(Program &program, const Shader *vs, const Shader *ps)
    {
        program.vsParams = glGetUniformLocation(program.name, kisak::gles::kVertexParamsUniform);
        program.psParams = glGetUniformLocation(program.name, kisak::gles::kPixelParamsUniform);
        program.vsBlock = glGetUniformBlockIndex(program.name, kisak::gles::kVertexConstantBlock);
        program.psBlock = glGetUniformBlockIndex(program.name, kisak::gles::kPixelConstantBlock);
        if (program.vsBlock != GL_INVALID_INDEX)
            glUniformBlockBinding(program.name, program.vsBlock, kVertexConstantBinding);
        if (program.psBlock != GL_INVALID_INDEX)
            glUniformBlockBinding(program.name, program.psBlock, kPixelConstantBinding);
        UseProgram(program.name);
        for (const ShaderSampler &sampler : vs->base.samplers)
        {
            const GLint location = glGetUniformLocation(program.name, kisak::gles::SamplerUniformName(false, sampler.reg).c_str());
            if (location >= 0)
                glUniform1i(location, static_cast<GLint>(kVertexSamplerBase + sampler.reg));
        }
        for (const ShaderSampler &sampler : ps->base.samplers)
        {
            const GLint location = glGetUniformLocation(program.name, kisak::gles::SamplerUniformName(true, sampler.reg).c_str());
            if (location >= 0)
                glUniform1i(location, static_cast<GLint>(sampler.reg));
        }
    }

    std::string CachePath(uint64_t hash)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_shaderCacheDir.empty() || !m_programBinary)
            return {};
        char name[32];
        snprintf(name, sizeof(name), "/%016llx.bin", static_cast<unsigned long long>(hash));
        return m_shaderCacheDir + name;
    }

    bool LoadProgramBinary(Program &program, const std::string &path)
    {
        if (path.empty())
            return false;
        FILE *file = fopen(path.c_str(), "rb");
        if (!file)
            return false;
        uint32_t format = 0;
        std::vector<uint8_t> data;
        bool read = fread(&format, sizeof(format), 1, file) == 1;
        if (read)
        {
            fseek(file, 0, SEEK_END);
            const long end = ftell(file);
            fseek(file, sizeof(format), SEEK_SET);
            if (end > static_cast<long>(sizeof(format)))
            {
                data.resize(static_cast<size_t>(end) - sizeof(format));
                read = fread(data.data(), 1, data.size(), file) == data.size();
            }
            else
                read = false;
        }
        fclose(file);
        if (!read)
            return false;
        program.name = glCreateProgram();
        glProgramBinary(program.name, format, data.data(), static_cast<GLsizei>(data.size()));
        GLint ok = 0;
        glGetProgramiv(program.name, GL_LINK_STATUS, &ok);
        if (!ok)
        {
            // Driver updates invalidate binaries; fall back to compiling.
            glDeleteProgram(program.name);
            program.name = 0;
            remove(path.c_str());
            return false;
        }
        return true;
    }

    void SaveProgramBinary(const Program &program, const std::string &path)
    {
        if (path.empty())
            return;
        GLint length = 0;
        glGetProgramiv(program.name, GL_PROGRAM_BINARY_LENGTH, &length);
        if (length <= 0)
            return;
        std::vector<uint8_t> data(static_cast<size_t>(length));
        GLenum format = 0;
        GLsizei written = 0;
        glGetProgramBinary(program.name, length, &written, &format, data.data());
        if (written <= 0)
            return;
        const std::string temporary = path + ".tmp";
        if (FILE *file = fopen(temporary.c_str(), "wb"))
        {
            const uint32_t format32 = format;
            const bool ok = fwrite(&format32, sizeof(format32), 1, file) == 1
                         && fwrite(data.data(), 1, static_cast<size_t>(written), file) == static_cast<size_t>(written);
            fclose(file);
            if (ok)
                rename(temporary.c_str(), path.c_str());
            else
                remove(temporary.c_str());
        }
    }

    Program *ProgramFor(const ProgramKey &key)
    {
        auto found = m_programs.find(key);
        if (found != m_programs.end())
            return found->second.ok ? &found->second : nullptr;
        Program &program = m_programs[key];

        GlslOptions vsOptions;
        vsOptions.depthSamplerMask = key.vsDepthMask;
        vsOptions.bgraInputMask = key.bgraMask;
        GlslOptions psOptions;
        psOptions.depthSamplerMask = key.psDepthMask;
        psOptions.availableVaryings = key.varyings;
        std::string vsSource, psSource;
        const GLuint vsObject = ShaderObject(key.vs, vsOptions, &vsSource);
        const GLuint psObject = vsObject ? ShaderObject(key.ps, psOptions, &psSource) : 0;
        if (!vsObject || !psObject)
            return nullptr;

        uint64_t hash = Fnv1a(vsSource.data(), vsSource.size());
        hash = Fnv1a(psSource.data(), psSource.size(), hash);
        hash = Fnv1a(m_rendererName.data(), m_rendererName.size(), hash);
        const std::string cachePath = CachePath(hash);
        if (!LoadProgramBinary(program, cachePath))
        {
            program.name = glCreateProgram();
            glAttachShader(program.name, vsObject);
            glAttachShader(program.name, psObject);
            if (m_programBinary)
                glProgramParameteri(program.name, GL_PROGRAM_BINARY_RETRIEVABLE_HINT, GL_TRUE);
            glLinkProgram(program.name);
            glDetachShader(program.name, vsObject);
            glDetachShader(program.name, psObject);
            GLint ok = 0;
            glGetProgramiv(program.name, GL_LINK_STATUS, &ok);
            if (!ok)
            {
                char info[4096] = {};
                glGetProgramInfoLog(program.name, sizeof(info), nullptr, info);
                LogOnce(std::string("program link failed: ") + info);
                DumpFailedSource(vsSource + "\n// ---- pixel ----\n" + psSource, info);
                glDeleteProgram(program.name);
                program.name = 0;
                return nullptr;
            }
            SaveProgramBinary(program, cachePath);
        }
        SetupProgram(program, key.vs, key.ps);
        program.ok = true;
        {
            std::lock_guard<std::mutex> lock(m_statsMutex);
            ++m_stats.programsLinked;
        }
        return &program;
    }

    // ---------------- Framebuffers ----------------

    static bool UsableColor(const TargetBinding &binding)
    {
        return binding.texture && binding.texture->name && !binding.texture->depth;
    }

    static bool UsableDepth(const TargetBinding &binding)
    {
        return binding.texture && binding.texture->name && binding.texture->depth;
    }

    void Attach(GLenum attachment, const TargetBinding &binding)
    {
        Texture *t = binding.texture;
        if (t->target == GL_TEXTURE_CUBE_MAP)
            glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, attachment, GL_TEXTURE_CUBE_MAP_POSITIVE_X + std::min<uint32_t>(binding.face, 5), t->name,
                                   static_cast<GLint>(binding.level));
        else if (t->target == GL_TEXTURE_3D)
            glFramebufferTextureLayer(GL_DRAW_FRAMEBUFFER, attachment, t->name, static_cast<GLint>(binding.level), static_cast<GLint>(binding.face));
        else
            glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, attachment, GL_TEXTURE_2D, t->name, static_cast<GLint>(binding.level));
    }

    // Binds the framebuffer for the targets in `state`; returns false when nothing is renderable.
    bool BindTargets(const TargetBinding *colors, const TargetBinding &depth)
    {
        FramebufferKey key;
        memset(&key, 0, sizeof(key));
        bool any = false;
        uint32_t width = 0, height = 0;
        for (uint32_t i = 0; i < kMaxColorTargets; ++i)
            if (UsableColor(colors[i]))
            {
                key.color[i] = colors[i];
                if (!any)
                {
                    width = LevelSize(colors[i].texture->desc.width, colors[i].level);
                    height = colors[i].texture->desc.kind == TextureKind::Cube ? width : LevelSize(colors[i].texture->desc.height, colors[i].level);
                }
                any = true;
            }
        if (UsableDepth(depth))
        {
            key.depth = depth;
            if (!any)
            {
                width = LevelSize(depth.texture->desc.width, depth.level);
                height = LevelSize(depth.texture->desc.height, depth.level);
            }
            any = true;
        }
        if (!any)
            return false;
        GLuint fbo = 0;
        auto found = m_framebuffers.find(key);
        if (found != m_framebuffers.end())
            fbo = found->second;
        else
        {
            glGenFramebuffers(1, &fbo);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo);
            GLenum drawBuffers[kMaxColorTargets] = {GL_NONE, GL_NONE, GL_NONE, GL_NONE};
            GLsizei drawCount = 0;
            for (uint32_t i = 0; i < kMaxColorTargets; ++i)
                if (key.color[i].texture)
                {
                    Attach(GL_COLOR_ATTACHMENT0 + i, key.color[i]);
                    drawBuffers[i] = GL_COLOR_ATTACHMENT0 + i;
                    drawCount = static_cast<GLsizei>(i + 1);
                }
            if (key.depth.texture)
                Attach(key.depth.texture->stencil ? GL_DEPTH_STENCIL_ATTACHMENT : GL_DEPTH_ATTACHMENT, key.depth);
            glDrawBuffers(drawCount, drawBuffers);
            const GLenum status = glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER);
            if (status != GL_FRAMEBUFFER_COMPLETE)
                LogOnce("incomplete framebuffer (0x" + std::to_string(status) + ")");
            m_framebuffers[key] = fbo;
            m_boundFramebuffer = fbo;
        }
        if (m_boundFramebuffer != fbo)
        {
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo);
            m_boundFramebuffer = fbo;
        }
        m_targetWidth = width;
        m_targetHeight = height;
        m_targetHasDepth = key.depth.texture != nullptr;
        m_targetHasStencil = key.depth.texture && key.depth.texture->stencil;
        m_targetNoAlpha = key.color[0].texture && key.color[0].texture->noAlpha;
        m_targetDepthScale = !key.depth.texture ? 16777216.0f
                           : key.depth.texture->desc.format == Format::D16 ? 65536.0f
                                                                           : 16777216.0f;
        return true;
    }

    // ---------------- Samplers ----------------

    GLenum WrapMode(Address address)
    {
        switch (address)
        {
        case Address::Mirror: return GL_MIRRORED_REPEAT;
        case Address::Clamp: return GL_CLAMP_TO_EDGE;
        case Address::Border: return m_borderClamp ? GL_CLAMP_TO_BORDER_EXT : GL_CLAMP_TO_EDGE;
        case Address::MirrorOnce: return m_mirrorClamp ? GL_MIRROR_CLAMP_TO_EDGE_EXT : GL_MIRRORED_REPEAT;
        default: return GL_REPEAT;
        }
    }

    GLuint SamplerFor(const SamplerState &s, bool compare, bool nearestOnly, bool mipmapped)
    {
        const bool border = s.addressU == Address::Border || s.addressV == Address::Border || s.addressW == Address::Border;
        const uint64_t key = static_cast<uint64_t>(s.addressU) | (static_cast<uint64_t>(s.addressV) << 4) | (static_cast<uint64_t>(s.addressW) << 8)
                           | (static_cast<uint64_t>(s.minFilter) << 12) | (static_cast<uint64_t>(s.magFilter) << 16)
                           | (static_cast<uint64_t>(mipmapped ? s.mipFilter : Filter::None) << 20)
                           | (static_cast<uint64_t>(s.maxAnisotropy) << 24) | (static_cast<uint64_t>(compare) << 32)
                           | (static_cast<uint64_t>(nearestOnly) << 33) | (border ? static_cast<uint64_t>(s.borderColor) << 34 : 0);
        auto found = m_samplers.find(key);
        if (found != m_samplers.end())
            return found->second;
        GLuint sampler = 0;
        glGenSamplers(1, &sampler);
        const bool linearMin = !nearestOnly && s.minFilter != Filter::Point && s.minFilter != Filter::None;
        const bool linearMag = !nearestOnly && s.magFilter != Filter::Point && s.magFilter != Filter::None;
        GLenum minFilter = linearMin ? GL_LINEAR : GL_NEAREST;
        if (mipmapped && s.mipFilter != Filter::None)
        {
            const bool linearMip = !nearestOnly && s.mipFilter != Filter::Point;
            minFilter = linearMin ? (linearMip ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR_MIPMAP_NEAREST)
                                  : (linearMip ? GL_NEAREST_MIPMAP_LINEAR : GL_NEAREST_MIPMAP_NEAREST);
        }
        glSamplerParameteri(sampler, GL_TEXTURE_MIN_FILTER, static_cast<GLint>(minFilter));
        glSamplerParameteri(sampler, GL_TEXTURE_MAG_FILTER, linearMag ? GL_LINEAR : GL_NEAREST);
        glSamplerParameteri(sampler, GL_TEXTURE_WRAP_S, static_cast<GLint>(WrapMode(s.addressU)));
        glSamplerParameteri(sampler, GL_TEXTURE_WRAP_T, static_cast<GLint>(WrapMode(s.addressV)));
        glSamplerParameteri(sampler, GL_TEXTURE_WRAP_R, static_cast<GLint>(WrapMode(s.addressW)));
        if (m_anisotropy && !nearestOnly && (s.minFilter == Filter::Anisotropic || s.magFilter == Filter::Anisotropic))
            glSamplerParameterf(sampler, GL_TEXTURE_MAX_ANISOTROPY_EXT, std::clamp<float>(s.maxAnisotropy, 1.0f, m_maxAnisotropy));
        if (border && m_borderClamp)
        {
            const uint32_t c = s.borderColor; // D3DCOLOR: A8R8G8B8
            const float color[4] = {((c >> 16) & 0xFF) / 255.0f, ((c >> 8) & 0xFF) / 255.0f, (c & 0xFF) / 255.0f, ((c >> 24) & 0xFF) / 255.0f};
            glSamplerParameterfv(sampler, GL_TEXTURE_BORDER_COLOR_EXT, color);
        }
        if (compare)
        {
            glSamplerParameteri(sampler, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
            glSamplerParameteri(sampler, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
        }
        m_samplers[key] = sampler;
        return sampler;
    }

    static bool TextureMatches(const Texture *texture, uint8_t type)
    {
        if (!texture || !texture->name || texture->depth)
            return false;
        switch (type)
        {
        case kTextureCube: return texture->desc.kind == TextureKind::Cube;
        case kTextureVolume: return texture->desc.kind == TextureKind::Volume;
        default: return texture->desc.kind == TextureKind::Texture2D;
        }
    }

    static uint32_t DepthSamplerMask(const Shader *shader, const DrawState &state, uint32_t firstSlot)
    {
        uint32_t mask = 0;
        for (const ShaderSampler &sampler : shader->base.samplers)
        {
            const uint32_t slot = firstSlot + sampler.reg;
            if (slot < kMaxSamplers && state.textures[slot] && state.textures[slot]->name && state.textures[slot]->depth
                && sampler.type != kTextureCube && sampler.type != kTextureVolume)
                mask |= 1u << sampler.reg;
        }
        return mask;
    }

    void BindShaderTextures(const Shader *shader, const DrawState &state, uint32_t firstSlot, uint32_t unitBase, uint32_t depthMask)
    {
        for (const ShaderSampler &sampler : shader->base.samplers)
        {
            const uint32_t slot = firstSlot + sampler.reg;
            const GLuint unit = unitBase + sampler.reg;
            if (slot >= kMaxSamplers || unit >= kTextureUnits)
                continue;
            Texture *texture = state.textures[slot];
            const bool depth = (depthMask >> sampler.reg) & 1;
            const uint8_t type = sampler.type == kTextureUnknown ? kTexture2D : sampler.type;
            GLenum target = type == kTextureCube ? GL_TEXTURE_CUBE_MAP : type == kTextureVolume ? GL_TEXTURE_3D : GL_TEXTURE_2D;
            GLuint name;
            bool nearestOnly = false, mipmapped = false;
            if (depth)
            {
                name = texture->name;
                mipmapped = texture->levels > 1;
            }
            else if (TextureMatches(texture, type) && PrepareSampledLevels(texture, unit))
            {
                name = texture->name;
                nearestOnly = texture->float32 && !m_floatLinear;
                mipmapped = (texture->desc.renderTarget ? texture->levels : texture->readyLevels) > 1;
            }
            else
                name = type == kTextureCube ? m_dummyCube : type == kTextureVolume ? m_dummy3D : m_dummy2D;
            if (depth && !name)
                name = m_dummyDepth;
            BindTexture(unit, target, name);
            BindSampler(unit, SamplerFor(state.samplers[slot], depth, nearestOnly, mipmapped));
        }
    }

    // ---------------- Render state ----------------

    void ApplyRenderState(const RenderState &rs)
    {
        // Blending
        SetEnabled(GL_BLEND, m_blend, rs.blendEnable);
        if (rs.blendEnable)
        {
            GLenum srcColor, dstColor, srcAlpha, dstAlpha;
            BlendFactors(rs.srcColor, rs.destColor, srcColor, dstColor);
            if (rs.separateAlphaBlend)
                BlendFactors(rs.srcAlpha, rs.destAlpha, srcAlpha, dstAlpha);
            else
            {
                srcAlpha = srcColor;
                dstAlpha = dstColor;
            }
            const GLenum colorOp = BlendOperation(rs.colorOp);
            const GLenum alphaOp = rs.separateAlphaBlend ? BlendOperation(rs.alphaOp) : colorOp;
            const uint64_t key = static_cast<uint64_t>(srcColor & 0xFFFF) | (static_cast<uint64_t>(dstColor & 0xFFFF) << 16)
                               | (static_cast<uint64_t>(srcAlpha & 0xFFFF) << 32) | (static_cast<uint64_t>(dstAlpha & 0xFFFF) << 48);
            const uint64_t opKey = static_cast<uint64_t>(colorOp) | (static_cast<uint64_t>(alphaOp) << 32);
            if (key != m_blendKey)
            {
                glBlendFuncSeparate(srcColor, dstColor, srcAlpha, dstAlpha);
                m_blendKey = key;
            }
            if (opKey != m_blendOpKey)
            {
                glBlendEquationSeparate(colorOp, alphaOp);
                m_blendOpKey = opKey;
            }
        }
        // X8 render targets keep alpha at one, as Direct3D reads it for DESTALPHA blending.
        SetColorMask(m_targetNoAlpha ? (rs.colorWriteMask & 7) : (rs.colorWriteMask & 0xF));

        // Depth
        const bool depthOn = m_targetHasDepth && rs.depthEnable;
        SetEnabled(GL_DEPTH_TEST, m_depthTest, depthOn);
        if (depthOn)
        {
            const GLenum func = CompareFunction(rs.depthFunc);
            if (m_depthFunc != func)
            {
                glDepthFunc(func);
                m_depthFunc = func;
            }
            SetDepthMask(rs.depthWrite);
        }

        // Stencil
        const bool stencilOn = m_targetHasStencil && rs.stencilEnable;
        SetEnabled(GL_STENCIL_TEST, m_stencilTest, stencilOn);
        if (stencilOn)
        {
            const StencilFace &front = rs.stencilFront;
            const StencilFace &back = rs.twoSidedStencil ? rs.stencilBack : rs.stencilFront;
            auto pack = [](const StencilFace &f) {
                return static_cast<uint64_t>(f.fail) | (static_cast<uint64_t>(f.depthFail) << 4) | (static_cast<uint64_t>(f.pass) << 8)
                     | (static_cast<uint64_t>(f.func) << 12);
            };
            const uint64_t key = pack(front) | (pack(back) << 16) | (static_cast<uint64_t>(rs.stencilRef) << 32)
                               | (static_cast<uint64_t>(rs.stencilReadMask) << 40);
            if (key != m_stencilKey)
            {
                glStencilFuncSeparate(GL_FRONT, CompareFunction(front.func), rs.stencilRef, rs.stencilReadMask);
                glStencilOpSeparate(GL_FRONT, StencilOperation(front.fail), StencilOperation(front.depthFail), StencilOperation(front.pass));
                glStencilFuncSeparate(GL_BACK, CompareFunction(back.func), rs.stencilRef, rs.stencilReadMask);
                glStencilOpSeparate(GL_BACK, StencilOperation(back.fail), StencilOperation(back.depthFail), StencilOperation(back.pass));
                m_stencilKey = key;
            }
            SetStencilWriteMask(rs.stencilWriteMask);
        }

        // Culling (see the winding note at the top of the file)
        SetEnabled(GL_CULL_FACE, m_cull, rs.cull != Cull::None);
        if (rs.cull != Cull::None)
        {
            const GLenum face = rs.cull == Cull::CounterClockwise ? GL_BACK : GL_FRONT;
            if (m_cullFace != face)
            {
                glCullFace(face);
                m_cullFace = face;
            }
        }

        // Depth bias: Direct3D 9 adds DEPTHBIAS in depth units; GL counts units of
        // the depth buffer's smallest resolvable difference.
        const bool offset = rs.depthBias != 0.0f || rs.slopeScaledDepthBias != 0.0f;
        SetEnabled(GL_POLYGON_OFFSET_FILL, m_polygonOffset, offset);
        if (offset)
        {
            const float units = rs.depthBias * m_targetDepthScale;
            if (m_offsetFactor != rs.slopeScaledDepthBias || m_offsetUnits != units)
            {
                glPolygonOffset(rs.slopeScaledDepthBias, units);
                m_offsetFactor = rs.slopeScaledDepthBias;
                m_offsetUnits = units;
            }
        }
    }

    // Returns false when the viewport or scissor leaves nothing to draw.
    bool ApplyViewportAndScissor(const DrawState &state, float &viewportWidth, float &viewportHeight)
    {
        const Viewport &vp = state.viewport;
        const GLint x = static_cast<GLint>(vp.x), y = static_cast<GLint>(vp.y);
        const GLint w = static_cast<GLint>(vp.width), h = static_cast<GLint>(vp.height);
        if (w <= 0 || h <= 0)
            return false;
        SetViewport(x, y, w, h);
        if (m_depthRange[0] != vp.minZ || m_depthRange[1] != vp.maxZ)
        {
            glDepthRangef(vp.minZ, vp.maxZ);
            m_depthRange[0] = vp.minZ;
            m_depthRange[1] = vp.maxZ;
        }
        viewportWidth = static_cast<float>(w);
        viewportHeight = static_cast<float>(h);
        if (state.render.scissorTest)
        {
            const int32_t tw = static_cast<int32_t>(m_targetWidth), th = static_cast<int32_t>(m_targetHeight);
            const int32_t left = std::clamp<int32_t>(state.scissor.left, 0, tw);
            const int32_t top = std::clamp<int32_t>(state.scissor.top, 0, th);
            const int32_t right = std::clamp<int32_t>(state.scissor.right, left, tw);
            const int32_t bottom = std::clamp<int32_t>(state.scissor.bottom, top, th);
            if (right <= left || bottom <= top)
                return false;
            SetEnabled(GL_SCISSOR_TEST, m_scissor, true);
            const GLint rect[4] = {left, top, right - left, bottom - top};
            if (memcmp(rect, m_scissorRect, sizeof(rect)) != 0)
            {
                glScissor(rect[0], rect[1], rect[2], rect[3]);
                memcpy(m_scissorRect, rect, sizeof(rect));
            }
        }
        else
            SetEnabled(GL_SCISSOR_TEST, m_scissor, false);
        return true;
    }

    // ---------------- Draws ----------------

    void SetupAttributes(const Shader *vs, const DrawState &state, int64_t baseVertexBytesScale, GLuint userBuffer, uint32_t userOffset,
                         uint32_t userStride)
    {
        uint32_t used = 0;
        for (const ShaderSemantic &input : vs->base.inputs)
        {
            const int slot = AttributeSlot(input.usage, input.index);
            if (slot < 0 || slot >= static_cast<int>(m_attributeSlots) || (used >> slot) & 1)
                continue;
            used |= 1u << slot;
            AttributeState &cached = m_attributes[slot];
            const VertexElement *element = FindElement(state.layout, input);
            AttributeFormat format{};
            GLuint buffer = 0;
            GLsizei stride = 0;
            uintptr_t offset = 0;
            bool ok = false;
            if (element && element->stream < kMaxStreams && AttributeFormatFor(element->type, format))
            {
                if (userBuffer && element->stream == 0)
                {
                    buffer = userBuffer;
                    stride = static_cast<GLsizei>(userStride);
                    offset = userOffset + element->offset;
                    ok = true;
                }
                else if (!userBuffer)
                {
                    const StreamBinding &stream = state.streams[element->stream];
                    if (stream.buffer && stream.buffer->name && stream.stride)
                    {
                        buffer = stream.buffer->name;
                        stride = static_cast<GLsizei>(stream.stride);
                        const int64_t base = static_cast<int64_t>(stream.offset) + element->offset + baseVertexBytesScale * stream.stride;
                        if (base >= 0)
                        {
                            offset = static_cast<uintptr_t>(base);
                            ok = true;
                        }
                    }
                }
            }
            if (ok)
            {
                if (!cached.enabled)
                {
                    glEnableVertexAttribArray(static_cast<GLuint>(slot));
                    cached.enabled = true;
                }
                if (cached.buffer != buffer || cached.stride != stride || cached.offset != offset || cached.format.size != format.size
                    || cached.format.type != format.type || cached.format.normalized != format.normalized)
                {
                    BindArrayBuffer(buffer);
                    glVertexAttribPointer(static_cast<GLuint>(slot), format.size, format.type, format.normalized, stride,
                                          reinterpret_cast<const void *>(offset));
                    cached.buffer = buffer;
                    cached.stride = stride;
                    cached.offset = offset;
                    cached.format = format;
                }
                cached.constantDefault = false;
            }
            else
            {
                if (cached.enabled)
                {
                    glDisableVertexAttribArray(static_cast<GLuint>(slot));
                    cached.enabled = false;
                }
                if (!cached.constantDefault)
                {
                    // Direct3D 9 reads a missing element as (0, 0, 0, 1).
                    glVertexAttrib4f(static_cast<GLuint>(slot), 0.0f, 0.0f, 0.0f, 1.0f);
                    cached.constantDefault = true;
                }
            }
        }
        for (uint32_t slot = 0; slot < m_attributeSlots; ++slot)
            if (!((used >> slot) & 1) && m_attributes[slot].enabled)
            {
                glDisableVertexAttribArray(slot);
                m_attributes[slot].enabled = false;
            }
    }

    void BindConstants(int index, uint32_t count, uint32_t offset)
    {
        if (!count)
            return;
        const GLuint buffer = m_currentUniformBuffer;
        const GLintptr byteOffset = offset;
        const GLsizeiptr size = static_cast<GLsizeiptr>(count) * 16;
        if (m_uboBuffer[index] != buffer || m_uboOffset[index] != byteOffset || m_uboSize[index] != size)
        {
            glBindBufferRange(GL_UNIFORM_BUFFER, index == 0 ? kVertexConstantBinding : kPixelConstantBinding, buffer, byteOffset, size);
            m_uboBuffer[index] = buffer;
            m_uboOffset[index] = byteOffset;
            m_uboSize[index] = size;
        }
    }

    void ExecuteDraw(const DrawRecord &r)
    {
        const DrawState &state = r.state;
        Shader *vs = state.vertexShader;
        Shader *ps = state.pixelShader;
        if (!vs || !ps || !vs->valid || !ps->valid)
            return;
        ProgramKey key;
        memset(&key, 0, sizeof(key));
        key.vs = vs;
        key.ps = ps;
        key.vsDepthMask = DepthSamplerMask(vs, state, kPixelSamplers);
        key.psDepthMask = DepthSamplerMask(ps, state, 0);
        key.varyings = vs->varyingMask;
        for (const ShaderSemantic &input : vs->base.inputs)
        {
            const int slot = AttributeSlot(input.usage, input.index);
            const VertexElement *element = slot >= 0 ? FindElement(state.layout, input) : nullptr;
            if (element && element->type == VertexType::Color)
                key.bgraMask |= 1u << slot;
        }
        Program *program = ProgramFor(key);
        if (!program)
            return;
        if (!BindTargets(state.color, state.depth))
            return;
        float viewportWidth = 0, viewportHeight = 0;
        if (!ApplyViewportAndScissor(state, viewportWidth, viewportHeight))
            return;
        ApplyRenderState(state.render);
        UseProgram(program->name);

        if (program->vsParams >= 0)
        {
            const float params[4] = {-1.0f / viewportWidth, 1.0f / viewportHeight, 0.0f, 0.0f};
            if (memcmp(params, program->vsParamsValue, sizeof(params)) != 0)
            {
                glUniform4fv(program->vsParams, 1, params);
                memcpy(program->vsParamsValue, params, sizeof(params));
            }
        }
        if (program->psParams >= 0)
        {
            const float params[4] = {state.render.alphaTest ? static_cast<float>(state.render.alphaFunc) : 0.0f, state.render.alphaRef / 255.0f, 0.0f,
                                     0.0f};
            if (memcmp(params, program->psParamsValue, sizeof(params)) != 0)
            {
                glUniform4fv(program->psParams, 1, params);
                memcpy(program->psParamsValue, params, sizeof(params));
            }
        }
        if (program->vsBlock != GL_INVALID_INDEX)
            BindConstants(0, vs->base.constantCount, r.vsUboOffset);
        if (program->psBlock != GL_INVALID_INDEX)
            BindConstants(1, ps->base.constantCount, r.psUboOffset);

        BindShaderTextures(vs, state, kPixelSamplers, kVertexSamplerBase, key.vsDepthMask);
        BindShaderTextures(ps, state, 0, 0, key.psDepthMask);

        const uint32_t count = VertexCount(r.primitive, r.primitiveCount);
        const GLenum mode = PrimitiveMode(r.primitive);
        if (!r.user)
        {
            for (const StreamBinding &stream : state.streams)
                if (stream.buffer)
                    stream.buffer->usedByDraw = true;
            if (r.indexed && state.indices)
                state.indices->usedByDraw = true;
        }
        if (m_skipDraws)
        {
            SetupAttributes(vs, state, 0, r.user ? m_currentStreamBuffer : 0, r.userOffset, r.userStride);
            if (r.indexed && state.indices)
                BindElementBuffer(state.indices->name);
        }
        else if (r.user)
        {
            SetupAttributes(vs, state, 0, m_currentStreamBuffer, r.userOffset, r.userStride);
            glDrawArrays(mode, 0, static_cast<GLsizei>(count));
        }
        else if (r.indexed)
        {
            if (!state.indices || !state.indices->name)
                return;
            const size_t indexSize = state.indices32 ? 4 : 2;
            if (r.start > state.indices->length / indexSize || count > state.indices->length / indexSize - r.start)
            {
                LogOnce("indexed draw exceeds its index buffer");
                return;
            }
            const bool nativeBase = r.baseVertex != 0 && m_drawElementsBaseVertex;
            SetupAttributes(vs, state, nativeBase ? 0 : r.baseVertex, 0, 0, 0);
            BindElementBuffer(state.indices->name);
            const GLenum type = state.indices32 ? GL_UNSIGNED_INT : GL_UNSIGNED_SHORT;
            const void *offset = reinterpret_cast<const void *>(static_cast<uintptr_t>(r.start) * indexSize);
            if (nativeBase)
                m_drawElementsBaseVertex(mode, static_cast<GLsizei>(count), type, offset, r.baseVertex);
            else
                glDrawElements(mode, static_cast<GLsizei>(count), type, offset);
        }
        else
        {
            SetupAttributes(vs, state, 0, 0, 0, 0);
            glDrawArrays(mode, static_cast<GLint>(r.start), static_cast<GLsizei>(count));
        }
        ++m_drawsThisFrame;
    }

    void ExecuteClear(const ClearRecord &r)
    {
        if (!BindTargets(r.state.color, r.state.depth))
            return;
        // Like the Metal backend's load-action clear: the whole attachment.
        SetEnabled(GL_SCISSOR_TEST, m_scissor, false);
        GLbitfield bits = 0;
        if (r.color)
        {
            SetColorMask(0xF);
            const float a = m_targetNoAlpha ? 1.0f : ((r.argb >> 24) & 0xFF) / 255.0f;
            glClearColor(((r.argb >> 16) & 0xFF) / 255.0f, ((r.argb >> 8) & 0xFF) / 255.0f, (r.argb & 0xFF) / 255.0f, a);
            bits |= GL_COLOR_BUFFER_BIT;
        }
        if (r.depth && m_targetHasDepth)
        {
            SetDepthMask(true);
            glClearDepthf(r.z);
            bits |= GL_DEPTH_BUFFER_BIT;
        }
        if (r.stencilClear && m_targetHasStencil)
        {
            SetStencilWriteMask(0xFF);
            glClearStencil(r.stencil);
            bits |= GL_STENCIL_BUFFER_BIT;
        }
        if (bits && !m_skipDraws)
            glClear(bits);
    }

    void DrawFullscreen(GLuint texture, float flip)
    {
        glBindVertexArray(m_blitVao);
        UseProgram(m_blitProgram);
        glUniform1f(m_blitFlipLocation, flip);
        SetEnabled(GL_BLEND, m_blend, false);
        SetEnabled(GL_DEPTH_TEST, m_depthTest, false);
        SetEnabled(GL_STENCIL_TEST, m_stencilTest, false);
        SetEnabled(GL_CULL_FACE, m_cull, false);
        SetEnabled(GL_SCISSOR_TEST, m_scissor, false);
        SetEnabled(GL_POLYGON_OFFSET_FILL, m_polygonOffset, false);
        SetColorMask(0xF);
        BindTexture(0, GL_TEXTURE_2D, texture);
        BindSampler(0, m_linearClampSampler);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glBindVertexArray(m_mainVao);
    }

    void ExecuteBlit(const BlitRecord &r)
    {
        const TargetBinding &source = r.source;
        const TargetBinding &destination = r.destination;
        if (!source.texture || !destination.texture || !source.texture->name || !destination.texture->name)
            return;
        if (source.texture->depth || destination.texture->depth || source.texture->desc.kind != TextureKind::Texture2D)
            return;
        TargetBinding colors[kMaxColorTargets] = {destination};
        if (!BindTargets(colors, TargetBinding{}))
            return;
        SetViewport(0, 0, static_cast<GLint>(m_targetWidth), static_cast<GLint>(m_targetHeight));
        DrawFullscreen(source.texture->name, 0.0f);
    }

    void ExecutePresent(const PresentRecord &r)
    {
        const auto waitStart = std::chrono::steady_clock::now();
        ApplyWindowChange();
        WaitForWindow();
        m_waitSeconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - waitStart).count();
        std::string screenshot;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            screenshot.swap(m_screenshotPath);
        }
        Texture *back = r.backBuffer.texture;
        if (!screenshot.empty() && back && back->name)
            WriteScreenshot(back, screenshot);
#if defined(KISAK_GLES_WINDOWED)
        if (m_surface != EGL_NO_SURFACE)
        {
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
            m_boundFramebuffer = 0;
            EGLint width = m_surfaceWidth, height = m_surfaceHeight;
            QueryWindowSize(width, height);
            SetViewport(0, 0, width, height);
            if (back && back->name)
                DrawFullscreen(back->name, 1.0f);
#if defined(__SWITCH__)
            // Uncapped: present without waiting for vertical blank. Set on the window
            // itself every frame, since Mesa's EGL may clamp eglSwapInterval(0) to 1.
            if (m_window)
                nwindowSetSwapInterval(static_cast<NWindow *>(m_window), 0);
#endif
            if (!eglSwapBuffers(m_display, m_surface))
            {
                const EGLint error = eglGetError();
                LogOnce("eglSwapBuffers failed (0x" + std::to_string(error) + ")");
                if (error == EGL_BAD_SURFACE || error == EGL_BAD_NATIVE_WINDOW)
                    DestroyWindowSurface();
            }
        }
#else
        // Headless: make sure the frame's work is submitted, as a swap would.
        glFlush();
#endif
        FinishFrame();
    }

    void FinishFrame()
    {
        const auto now = std::chrono::steady_clock::now();
        if (m_secondStart.time_since_epoch().count() == 0)
            m_secondStart = now;
        ++m_framesThisSecond;
        const double elapsed = std::chrono::duration<double>(now - m_secondStart).count();
        std::lock_guard<std::mutex> lock(m_statsMutex);
        ++m_stats.frames;
        m_stats.drawsLastFrame = m_drawsThisFrame;
        m_drawsThisFrame = 0;
        if (elapsed >= 1.0)
        {
            m_stats.glBusyMsPerFrame = m_framesThisSecond ? m_busySeconds * 1000.0 / m_framesThisSecond : 0.0;
            m_busySeconds = 0.0;
            double perFrame[kTimeCategories];
            for (int i = 0; i < kTimeCategories; ++i)
            {
                perFrame[i] = m_framesThisSecond ? m_categorySeconds[i] * 1000.0 / m_framesThisSecond : 0.0;
                m_categorySeconds[i] = 0.0;
            }
            m_stats.lastSecondFps = m_framesThisSecond / elapsed;
            m_framesThisSecond = 0;
            m_secondStart = now;
            static int reports = 0;
            if (++reports % 10 == 1)
                Log("%.1f fps, %u draws per frame, GL thread %.2f ms per frame (staging %.1f, draws %.1f, textures %.1f, buffers %.1f, "
                    "present %.1f, other %.1f), %u programs",
                    m_stats.lastSecondFps, m_stats.drawsLastFrame, m_stats.glBusyMsPerFrame, perFrame[kTimeStage], perFrame[kTimeDraw],
                    perFrame[kTimeTexture], perFrame[kTimeBuffer], perFrame[kTimePresent], perFrame[kTimeOther], m_stats.programsLinked);
        }
    }

    void WriteScreenshot(Texture *texture, const std::string &path)
    {
        const uint32_t width = texture->desc.width, height = texture->desc.height;
        GLuint fbo = 0;
        glGenFramebuffers(1, &fbo);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
        glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture->name, 0);
        std::vector<uint8_t> pixels(static_cast<size_t>(width) * height * 4);
        glReadPixels(0, 0, static_cast<GLsizei>(width), static_cast<GLsizei>(height), GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
        glDeleteFramebuffers(1, &fbo);
        if (FILE *file = fopen(path.c_str(), "wb"))
        {
            // Rows are already in Direct3D order: row 0 is the top of the image.
            fprintf(file, "P6\n%u %u\n255\n", width, height);
            for (size_t i = 0; i < pixels.size(); i += 4)
                fwrite(&pixels[i], 1, 3, file);
            fclose(file);
            Log("screenshot written to %s", path.c_str());
        }
    }

    // ---------------- Batch execution ----------------

    void StageBatch()
    {
        // Gather every draw's constants (and user vertices) for one upload each.
        m_uniformStaging.clear();
        m_streamStaging.clear();
        uint8_t *cursor = m_working.data();
        uint8_t *end = cursor + m_working.size();
        while (cursor < end)
        {
            RecordHeader header;
            memcpy(&header, cursor, sizeof(header));
            if (header.op == Op::Draw)
            {
                auto *record = reinterpret_cast<DrawRecord *>(cursor + sizeof(RecordHeader));
                const uint8_t *constants = cursor + sizeof(RecordHeader) + sizeof(DrawRecord);
                auto append = [&](const uint8_t *data, uint32_t registers, uint32_t declared) -> uint32_t {
                    const size_t aligned = (m_uniformStaging.size() + m_uboAlignment - 1) / m_uboAlignment * m_uboAlignment;
                    m_uniformStaging.resize(aligned + static_cast<size_t>(std::max(registers, declared)) * 16, 0);
                    if (registers)
                        memcpy(m_uniformStaging.data() + aligned, data, static_cast<size_t>(registers) * 16);
                    return static_cast<uint32_t>(aligned);
                };
                const Shader *vs = record->state.vertexShader;
                const Shader *ps = record->state.pixelShader;
                record->vsUboOffset = append(constants, record->vsConstants, vs ? vs->base.constantCount : 0);
                record->psUboOffset = append(constants + static_cast<size_t>(record->vsConstants) * 16, record->psConstants,
                                             ps ? ps->base.constantCount : 0);
                if (record->user)
                {
                    const uint8_t *vertices = constants + static_cast<size_t>(record->vsConstants + record->psConstants) * 16;
                    const size_t aligned = (m_streamStaging.size() + 15) & ~size_t(15);
                    m_streamStaging.resize(aligned + record->userBytes);
                    memcpy(m_streamStaging.data() + aligned, vertices, record->userBytes);
                    record->userOffset = static_cast<uint32_t>(aligned);
                }
            }
            cursor += header.size;
        }
        m_uniformSlotUsed = m_streamSlotUsed = nullptr;
        if (!m_uniformStaging.empty())
        {
            m_currentUniformBuffer = UploadStream(m_uniformSlots, GL_UNIFORM_BUFFER, m_uniformStaging, m_uniformSlotUsed);
            for (int i = 0; i < 2; ++i)
                m_uboBuffer[i] = ~0u; // new contents: rebind ranges
        }
        if (!m_streamStaging.empty())
        {
            m_currentStreamBuffer = UploadStream(m_streamSlots, GL_ARRAY_BUFFER, m_streamStaging, m_streamSlotUsed);
            for (auto &attribute : m_attributes)
                if (attribute.buffer == m_currentStreamBuffer)
                    attribute.buffer = ~0u;
        }
    }

    // Per-batch staging buffers (constants, user vertices): reused once the GPU
    // has finished the batch that last read them, so steady state allocates nothing.
    struct StreamSlot
    {
        GLuint name = 0;
        size_t capacity = 0;
        GLsync fence = nullptr;
    };

    GLuint UploadStream(std::deque<StreamSlot> &slots, GLenum target, const std::vector<uint8_t> &data, StreamSlot *&used)
    {
        StreamSlot *slot = nullptr;
        for (StreamSlot &candidate : slots)
            if (!candidate.fence || Signaled(candidate.fence))
            {
                slot = &candidate;
                break;
            }
        if (!slot)
        {
            slots.emplace_back();
            slot = &slots.back();
            glGenBuffers(1, &slot->name);
        }
        if (slot->fence)
        {
            glDeleteSync(slot->fence);
            slot->fence = nullptr;
        }
        if (target == GL_ARRAY_BUFFER)
            BindArrayBuffer(slot->name);
        else
            glBindBuffer(target, slot->name);
        if (slot->capacity < data.size())
        {
            slot->capacity = std::max<size_t>(data.size() + data.size() / 2, 256u * 1024u);
            glBufferData(target, static_cast<GLsizeiptr>(slot->capacity), nullptr, GL_STREAM_DRAW);
        }
        glBufferSubData(target, 0, static_cast<GLsizeiptr>(data.size()), data.data());
        used = slot;
        return slot->name;
    }

    void CheckError(Op op)
    {
        const GLenum error = glGetError();
        if (error != GL_NO_ERROR)
            LogOnce("GL error 0x" + std::to_string(error) + " after op " + std::to_string(static_cast<int>(op)));
    }

    // Where the GL thread's time goes, per presented frame (logged with the FPS).
    enum TimeCategory { kTimeStage, kTimeDraw, kTimeTexture, kTimeBuffer, kTimePresent, kTimeOther, kTimeCategories };
    static TimeCategory CategoryFor(Op op)
    {
        switch (op)
        {
        case Op::Draw: case Op::Clear: case Op::Blit: return kTimeDraw;
        case Op::CreateTexture: case Op::DestroyTexture: case Op::UploadTexture: return kTimeTexture;
        case Op::CreateBuffer: case Op::DestroyBuffer: case Op::UploadBuffer: return kTimeBuffer;
        case Op::Present: return kTimePresent;
        default: return kTimeOther;
        }
    }

    void Execute()
    {
        if (m_working.empty())
            return;
        using Clock = std::chrono::steady_clock;
        const auto stageStart = Clock::now();
        StageBatch();
        auto opStart = Clock::now();
        m_categorySeconds[kTimeStage] += std::chrono::duration<double>(opStart - stageStart).count();
        uint8_t *cursor = m_working.data();
        uint8_t *end = cursor + m_working.size();
        while (cursor < end)
        {
            RecordHeader header;
            memcpy(&header, cursor, sizeof(header));
            uint8_t *payload = cursor + sizeof(RecordHeader);
            switch (header.op)
            {
            case Op::CreateTexture: ExecuteCreateTexture(static_cast<Texture *>(reinterpret_cast<ObjectRecord *>(payload)->object)); break;
            case Op::DestroyTexture: ExecuteDestroyTexture(static_cast<Texture *>(reinterpret_cast<ObjectRecord *>(payload)->object)); break;
            case Op::UploadTexture:
                ExecuteUploadTexture(*reinterpret_cast<TextureUploadRecord *>(payload), payload + sizeof(TextureUploadRecord));
                break;
            case Op::CreateBuffer: ExecuteCreateBuffer(static_cast<Buffer *>(reinterpret_cast<ObjectRecord *>(payload)->object)); break;
            case Op::DestroyBuffer: ExecuteDestroyBuffer(static_cast<Buffer *>(reinterpret_cast<ObjectRecord *>(payload)->object)); break;
            case Op::UploadBuffer:
                ExecuteUploadBuffer(*reinterpret_cast<BufferUploadRecord *>(payload), payload + sizeof(BufferUploadRecord));
                break;
            case Op::DestroyShader: ExecuteDestroyShader(static_cast<Shader *>(reinterpret_cast<ObjectRecord *>(payload)->object)); break;
            case Op::DestroyLayout: delete static_cast<VertexLayout *>(reinterpret_cast<ObjectRecord *>(payload)->object); break;
            case Op::Draw: ExecuteDraw(*reinterpret_cast<DrawRecord *>(payload)); break;
            case Op::Clear: ExecuteClear(*reinterpret_cast<ClearRecord *>(payload)); break;
            case Op::Blit: ExecuteBlit(*reinterpret_cast<BlitRecord *>(payload)); break;
            case Op::Present:
                ExecutePresent(*reinterpret_cast<PresentRecord *>(payload));
                {
                    std::lock_guard<std::mutex> lock(m_mutex);
                    --m_queuedPresents;
                }
                m_spaceCv.notify_all();
                break;
            }
            if (m_debug)
                CheckError(header.op);
            const auto opEnd = Clock::now();
            m_categorySeconds[CategoryFor(header.op)] += std::chrono::duration<double>(opEnd - opStart).count();
            opStart = opEnd;
            cursor += header.size;
        }
        if (m_uniformSlotUsed || m_streamSlotUsed)
        {
            GLsync fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
            if (m_uniformSlotUsed)
                m_uniformSlotUsed->fence = fence;
            if (m_streamSlotUsed)
                m_streamSlotUsed->fence = m_uniformSlotUsed ? glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0) : fence;
        }
    }

    using DrawElementsBaseVertexFn = void(GL_APIENTRYP)(GLenum, GLsizei, GLenum, const void *, GLint);

    // Producer/consumer state (m_mutex)
    std::mutex m_mutex;
    std::condition_variable m_cv;
    std::condition_variable m_spaceCv;
    std::condition_variable m_initCv;
    std::condition_variable m_windowCv;
    std::vector<uint8_t> m_pending;
    std::vector<uint8_t> m_working;
    int m_queuedPresents = 0;
    bool m_consumerWaiting = false;
    bool m_initDone = false;
    bool m_initOk = false;
    void *m_requestedWindow = nullptr;
    bool m_windowChanged = false;
    uint64_t m_windowSerial = 0;
    uint64_t m_appliedWindowSerial = 0;
    std::string m_shaderCacheDir;
    std::string m_screenshotPath;
    std::thread m_thread;
    double m_categorySeconds[kTimeCategories] = {}; // GL thread only
    bool m_shutdown = false; // guarded by m_mutex
    bool m_stopped = false;  // guarded by m_mutex

    std::mutex m_statsMutex;
    gles::FrameStats m_stats;
    std::string m_rendererName;

    // GL thread only
    void *m_window = nullptr;
    EGLDisplay m_display = EGL_NO_DISPLAY;
    EGLConfig m_config = nullptr;
    EGLContext m_context = EGL_NO_CONTEXT;
    EGLSurface m_surface = EGL_NO_SURFACE;
    EGLSurface m_pbuffer = EGL_NO_SURFACE;
    EGLint m_surfaceWidth = 0;
    EGLint m_surfaceHeight = 0;
    bool m_surfaceless = false;

    std::unordered_set<std::string> m_extensions;
    bool m_s3tc = false;
    bool m_anisotropy = false;
    float m_maxAnisotropy = 1.0f;
    bool m_borderClamp = false;
    bool m_mirrorClamp = false;
    bool m_floatLinear = false;
    bool m_colorBufferFloat = false;
    bool m_colorBufferHalfFloat = false;
    bool m_programBinary = false;
    bool m_debug = false;
    uint32_t m_uboAlignment = 256;
    uint32_t m_attributeSlots = 16;
    DrawElementsBaseVertexFn m_drawElementsBaseVertex = nullptr;

    GLuint m_mainVao = 0;
    GLuint m_blitVao = 0;
    GLuint m_blitProgram = 0;
    GLint m_blitFlipLocation = -1;
    GLuint m_linearClampSampler = 0;
    GLuint m_dummy2D = 0;
    GLuint m_dummyCube = 0;
    GLuint m_dummy3D = 0;
    GLuint m_dummyDepth = 0;
    std::deque<StreamSlot> m_uniformSlots; // deque: slot pointers stay valid as it grows
    std::deque<StreamSlot> m_streamSlots;
    StreamSlot *m_uniformSlotUsed = nullptr;
    StreamSlot *m_streamSlotUsed = nullptr;
    GLuint m_currentUniformBuffer = 0;
    GLuint m_currentStreamBuffer = 0;
    std::vector<uint8_t> m_uniformStaging;
    std::vector<uint8_t> m_streamStaging;
    std::vector<uint8_t> m_convert;
    std::vector<uint16_t> m_convert565;
    bool m_highQualityTextures = false; // KISAK_TEXTURE_QUALITY=high: decoded DXT1 stays RGBA8

    std::unordered_map<ProgramKey, Program, ProgramKeyHash> m_programs;
    std::unordered_map<FramebufferKey, GLuint, FramebufferKeyHash> m_framebuffers;
    std::unordered_map<uint64_t, GLuint, SamplerKeyHash> m_samplers;

    // Cached GL state
    GLuint m_boundProgram = ~0u;
    GLuint m_boundFramebuffer = ~0u;
    int m_blend = -1;
    uint64_t m_blendKey = ~0ull;
    uint64_t m_blendOpKey = ~0ull;
    uint8_t m_colorMask = 0xFF;
    int m_depthTest = -1;
    GLenum m_depthFunc = 0;
    int m_depthMask = -1;
    int m_stencilTest = -1;
    uint64_t m_stencilKey = ~0ull;
    int m_stencilWriteMask = -1;
    int m_cull = -1;
    GLenum m_cullFace = 0;
    int m_polygonOffset = -1;
    float m_offsetFactor = 1e30f;
    float m_offsetUnits = 1e30f;
    int m_scissor = -1;
    GLint m_scissorRect[4] = {-1, -1, -1, -1};
    GLint m_viewportRect[4] = {-1, -1, -1, -1};
    float m_depthRange[2] = {-1.0f, -1.0f};
    GLuint m_arrayBuffer = ~0u;
    GLuint m_elementBuffer = ~0u;
    AttributeState m_attributes[kAttributeSlots];
    GLuint m_boundTextures[kTextureUnits][3];
    GLuint m_boundSamplers[kTextureUnits];
    GLuint m_activeUnit = ~0u;
    GLuint m_uboBuffer[2] = {~0u, ~0u};
    GLintptr m_uboOffset[2] = {-1, -1};
    GLsizeiptr m_uboSize[2] = {-1, -1};

    // Current render target
    uint32_t m_targetWidth = 0;
    uint32_t m_targetHeight = 0;
    bool m_targetHasDepth = false;
    bool m_targetHasStencil = false;
    bool m_targetNoAlpha = false;
    float m_targetDepthScale = 16777216.0f;

    // Frame statistics
    uint32_t m_drawsThisFrame = 0;
    uint32_t m_framesThisSecond = 0;
    double m_busySeconds = 0.0;
    double m_waitSeconds = 0.0;
    bool m_skipDraws = false; // host profiling: everything but rasterization
    std::chrono::steady_clock::time_point m_secondStart{};
};

Context *g = nullptr;
std::mutex g_startLock;
std::string g_shaderCacheDir; // set before Initialize; guarded by g_startLock
void *g_latestWindow = nullptr; // newest SetNativeWindow value; guarded by g_startLock
bool g_windowSet = false;

} // namespace

// ---------------------------------------------------------------------------
// Public interface (metal_backend.h)

bool Initialize(void *view)
{
    std::lock_guard<std::mutex> guard(g_startLock);
    if (g)
        return true;
    // A window handed over before the device existed wins over the creation-time view.
    // On Android a null window is fine: presents wait until the activity provides one.
    if (g_windowSet)
        view = g_latestWindow;
    auto *context = new Context();
    if (!g_shaderCacheDir.empty())
        context->SetShaderCache(g_shaderCacheDir.c_str());
    if (!context->Start(view))
    {
        Log("backend unavailable; running headless");
        delete context;
        return false;
    }
    g = context;
    return true;
}

bool Available()
{
    return g != nullptr;
}

Texture *CreateTexture(const TextureDesc &desc)
{
    if (!g)
        return nullptr;
    auto *texture = new Texture();
    texture->desc = desc;
    g->Push(Op::CreateTexture, ObjectRecord{texture});
    return texture;
}

void DestroyTexture(Texture *texture)
{
    if (!texture)
        return;
    if (!g)
    {
        delete texture;
        return;
    }
    g->Push(Op::DestroyTexture, ObjectRecord{texture});
}

void UploadTexture(Texture *texture, uint32_t face, uint32_t level, const uint8_t *bits, size_t size)
{
    if (!g || !texture || !bits || !size)
        return;
    g->Push(Op::UploadTexture, TextureUploadRecord{texture, face, level, size}, bits, size);
}

Buffer *CreateBuffer(size_t length)
{
    if (!g || !length)
        return nullptr;
    auto *buffer = new Buffer();
    buffer->length = length;
    g->Push(Op::CreateBuffer, ObjectRecord{buffer});
    return buffer;
}

void DestroyBuffer(Buffer *buffer)
{
    if (!buffer)
        return;
    if (!g)
    {
        delete buffer;
        return;
    }
    g->Push(Op::DestroyBuffer, ObjectRecord{buffer});
}

void UploadBuffer(Buffer *buffer, size_t offset, const uint8_t *data, size_t size, BufferUpdate update)
{
    if (!g || !buffer || !data || !size || offset >= buffer->length)
        return;
    size = std::min(size, buffer->length - offset);
    g->Push(Op::UploadBuffer, BufferUploadRecord{buffer, offset, size, update}, data, size);
}

Shader *CreateShader(const uint32_t *tokens, size_t count)
{
    if (!g || !tokens || !count)
        return nullptr;
    auto *shader = new Shader();
    shader->tokens.assign(tokens, tokens + count);
    shader->valid = kisak::gles::TranslateShader(tokens, count, {}, shader->base);
    if (!shader->valid)
    {
        LogOnce("shader rejected: " + shader->base.error);
        return shader;
    }
    if (!shader->base.pixel)
        for (const ShaderSemantic &output : shader->base.outputs)
        {
            const int bit = VaryingBit(output.usage, output.index);
            if (bit >= 0)
                shader->varyingMask |= 1u << bit;
        }
    return shader;
}

void DestroyShader(Shader *shader)
{
    if (!shader)
        return;
    if (!g)
    {
        delete shader;
        return;
    }
    g->Push(Op::DestroyShader, ObjectRecord{shader});
}

VertexLayout *CreateVertexLayout(const VertexElement *elements, size_t count)
{
    if (!g)
        return nullptr;
    auto *layout = new VertexLayout();
    layout->elements.assign(elements, elements + count);
    return layout;
}

void DestroyVertexLayout(VertexLayout *layout)
{
    if (!layout)
        return;
    if (!g)
    {
        delete layout;
        return;
    }
    g->Push(Op::DestroyLayout, ObjectRecord{layout});
}

namespace {

bool PrepareDrawRecord(const DrawState &state, DrawRecord &record)
{
    const Shader *vs = state.vertexShader;
    const Shader *ps = state.pixelShader;
    if (!vs || !ps || !vs->valid || !ps->valid)
        return false;
    memset(&record, 0, sizeof(record));
    record.state = state;
    record.state.vertexConstants = nullptr;
    record.state.pixelConstants = nullptr;
    record.vsConstants = state.vertexConstants ? std::min<uint32_t>(vs->base.constantCount, 256) : 0;
    record.psConstants = state.pixelConstants ? std::min<uint32_t>(ps->base.constantCount, 224) : 0;
    return true;
}

} // namespace

void Draw(const DrawState &state, Primitive primitive, uint32_t primitiveCount, bool indexed, int32_t baseVertex, uint32_t start)
{
    if (!g || !primitiveCount)
        return;
    DrawRecord record;
    if (!PrepareDrawRecord(state, record))
        return;
    record.primitive = primitive;
    record.primitiveCount = primitiveCount;
    record.indexed = indexed;
    record.baseVertex = baseVertex;
    record.start = start;
    g->Push(Op::Draw, record, state.vertexConstants, static_cast<size_t>(record.vsConstants) * 16, state.pixelConstants,
            static_cast<size_t>(record.psConstants) * 16);
}

void DrawUserPrimitives(const DrawState &state, Primitive primitive, uint32_t primitiveCount, const void *vertices, uint32_t stride)
{
    if (!g || !primitiveCount || !vertices || !stride)
        return;
    DrawRecord record;
    if (!PrepareDrawRecord(state, record))
        return;
    const uint32_t count = VertexCount(primitive, primitiveCount);
    record.primitive = primitive;
    record.primitiveCount = primitiveCount;
    record.user = true;
    record.userStride = stride;
    record.userBytes = count * stride;
    for (StreamBinding &stream : record.state.streams)
        stream = StreamBinding{};
    g->Push(Op::Draw, record, state.vertexConstants, static_cast<size_t>(record.vsConstants) * 16, state.pixelConstants,
            static_cast<size_t>(record.psConstants) * 16, vertices, record.userBytes);
}

void Clear(const DrawState &state, bool color, bool depth, bool stencil, uint32_t argb, float z, uint8_t stencilValue)
{
    if (!g || (!color && !depth && !stencil))
        return;
    ClearRecord record;
    memset(&record, 0, sizeof(record));
    record.state = state;
    record.state.vertexConstants = nullptr;
    record.state.pixelConstants = nullptr;
    record.argb = argb;
    record.z = z;
    record.stencil = stencilValue;
    record.color = color;
    record.depth = depth;
    record.stencilClear = stencil;
    g->Push(Op::Clear, record);
}

void Blit(const TargetBinding &source, const TargetBinding &destination)
{
    if (!g)
        return;
    g->Push(Op::Blit, BlitRecord{source, destination});
}

void Present(const TargetBinding &backBuffer)
{
    if (!g)
        return;
    g->Push(Op::Present, PresentRecord{backBuffer});
}

} // namespace kisak::metal

// ---------------------------------------------------------------------------
// Platform hooks (gles_platform.h)

namespace kisak::gles {

void SetNativeWindow(void *window)
{
    std::lock_guard<std::mutex> guard(kisak::metal::g_startLock);
    kisak::metal::g_latestWindow = window;
    kisak::metal::g_windowSet = true;
    if (kisak::metal::g)
        kisak::metal::g->SetWindow(window);
}

void SetShaderCacheDirectory(const char *path)
{
    if (path)
        mkdir(path, 0755);
    std::lock_guard<std::mutex> guard(kisak::metal::g_startLock);
    kisak::metal::g_shaderCacheDir = path ? path : "";
    if (kisak::metal::g)
        kisak::metal::g->SetShaderCache(path);
}

void RequestScreenshot(const char *path)
{
    if (kisak::metal::g)
        kisak::metal::g->RequestScreenshot(path);
}

FrameStats GetFrameStats()
{
    return kisak::metal::g ? kisak::metal::g->Stats() : FrameStats{};
}

bool Shutdown()
{
    return kisak::metal::g ? kisak::metal::g->Shutdown(std::chrono::seconds(3)) : true;
}

const char *RendererDescription()
{
    static thread_local std::string text;
    text = kisak::metal::g ? kisak::metal::g->Renderer() : std::string();
    return text.c_str();
}

} // namespace kisak::gles
