// SpeedBreaker runtime. GPL-3.0-or-later (see COPYING).
//
// Xenos shader microcode -> GLSL 4.60 (compiled to SPIR-V at runtime).
//
// Semantics follow Xenia's SPIR-V translator (BSD): Shader Model 3 rules for
// multiplication (+-0 * anything = +0), max/min NaN behaviour, predicates,
// kills, address/loop registers, vertex fetch formats and normalisation.
// Instruction encodings come from Xenia's ucode.h (gpu/xenos/).
//
// Resource model (shared by every shader):
//   set 0, binding 0  SharedMemory: guest physical memory as uint[] (words
//                     hold big-endian data; fetches swap per fetch constant)
//   set 0, binding 1  XenosConstants: float constants c[512], fetch constants,
//                     bool and loop constants, draw parameters
//   set 1, binding 0/1/2  sampler2D / sampler3D / samplerCube arrays [32],
//                     indexed by texture fetch constant slot
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace gpu
{
    enum class ShaderStage : uint32_t { Vertex = 0, Pixel = 1 };

    struct TranslatedShader
    {
        bool ok = false;
        std::string error;        // first translation error, if any
        std::string glsl;

        uint32_t registerCount = 0;
        uint32_t interpolatorMask = 0;   // VS: written; PS: read
        uint32_t colorTargetMask = 0;    // PS: oC# written
        bool writesDepth = false;
        bool usesKill = false;
        bool usesMemExport = false;
        uint32_t vertexFetchMask = 0;    // fetch constant slots used by vfetch (x3 dwords... slot = const index)
        uint32_t vertexFetchConstants[3] = {};  // the vertex fetch constants (0..95) vfetch reads
        // Per vertex fetch constant (0..95), for a vertex shader: the largest
        // dword stride its vfetches use, and the furthest dword past a
        // vertex's start they read (offset + 4); vertexIndexOther marks the
        // constants some vfetch of which doesn't index by the vertex index as
        // it comes in (r0.x, before anything writes r0), a negative offset, or
        // a pixel shader's. The others read only the draw's vertices' records:
        // the renderer copies or guards just those (HFR M3: the dynamic
        // buffers' other slots stay writable).
        uint8_t vertexStride[96] = {};
        uint8_t vertexExtent[96] = {};
        uint32_t vertexIndexOther[3] = {};
        uint32_t texture2DMask = 0;      // texture fetch slots used, by dimension
        uint32_t texture3DMask = 0;
        uint32_t textureCubeMask = 0;
        // Float constants the shader reads (by absolute index, 0..255 of its
        // stage). Packed: those reads use slots 0..N-1 in index order, so the
        // host uploads only the N used constants (not with relative reads).
        uint64_t constUsed[4] = {};
        bool constRelative = false;
        bool constPacked = false;
    };

    // NFSMW_CP_OPT bit 8 (on by default): translate shaders with packed constants.
    bool PackedConstantsEnabled();

    // NFSMW_CONST_REL_RING (on by default): relative constant reads (constRel)
    // come from the ring's storage buffer rather than the uniform buffer.
    bool RelativeConstantsFromRing();

    // Registers as separate variables (r0, r1, ...) instead of the array r[]
    // in shaders without relative register addressing: bit 0 vertex, bit 1
    // pixel shaders. AMD's Windows driver (RX 6000) picks the wrong lighting
    // row in Most Wanted's far verge shader with the array (issue #67). The
    // renderer sets the default from the driver (pixel shaders, 2, on AMD's
    // proprietary driver: the half the fix needs; off elsewhere);
    // NFSMW_SCALAR_REGS=0..3 overrides it.
    void SetScalarRegistersDefault(uint32_t stageMask);
    // Counted loops as structured `for` loops instead of the pc state machine (Mali's compiler: the default there;
    // NFSMW_STRUCTURED_LOOPS=0/1 overrides).
    void SetStructuredLoopsDefault(bool on);
    bool StructuredLoops();
    // Texture lookups kept finite (Adreno's default, NFSMW_SAFE_SAMPLING=0/1 overrides): a cube direction with an
    // infinite or NaN component becomes +Z, a 3D coordinate's NaN 0, a LOD or bias NaN 0 and within +-32.
    void SetSafeSamplingDefault(bool on);
    // SM3 multiplies: 0 exact, 1 nan, 2 dot, 3 ieee, 4 smart (NFSMW_XMUL=exact|nan|dot|ieee|smart overrides; see
    // shader_translator.cpp).
    void SetXmulDefault(int mode);
    // A vertex fetch of the vertex's own record looks for its snapshot once, not at every word (NFSMW_VFETCH_BLOCK=0/1).
    void SetVertexFetchBlockDefault(bool on);
    // Shaders translated from now on as before the smart multiply and the block fetches (legacyXmul: the SM3
    // multiply's old mode, 0 exact or 2 dot), or as now: NFSMW_SHD_AB's alternation (renderer.cpp).
    void SetTranslatorLegacy(bool on, int legacyXmul);
    // The same by round: 0 as before the first round, 1 the first round (smart multiply, block vertex fetches),
    // 2 now (hand-written replacements by hash; with NFSMW_VFETCH_QUADS=1 also the record vectors and r0.yzw writes
    // keeping the vertex's own record).
    void SetTranslatorLevel(int level, int legacyXmul);
    int TranslatorLevel();
    // Android port (round 2, shader_hand.cpp): the shader's hand-written form by hash, its body in place of the
    // translated one (same arithmetic; products of finite values as plain products). False: none for it, or
    // NFSMW_HAND=0, or an earlier TranslatorLevel. NFSMW_HAND=<hash>[,...]: only those.
    bool HandWritten(uint64_t hash, ShaderStage stage, std::string& glsl);
    // NFSMW_SHD_AB_CYCLE: the NFSMW_HAND value from now on (empty: back to the environment's).
    void SetHandOverride(const std::string& spec);
    // The smart SM3 multiply is what shaders are translated with now (hand-written replacements follow it).
    bool SmartXmulActive();
    bool SafeSampling();
    uint32_t ScalarRegisters();
    // NFSMW_SHD_AB_CYCLE's S<n>: ScalarRegisters() from now on (-1: back to the default and NFSMW_SCALAR_REGS).
    void SetScalarRegistersOverride(int stageMask);
    // NFSMW_SHD_AB_CYCLE's Q<0|1>: the record vectors (NFSMW_VFETCH_QUADS) from now on (-1: back to the default).
    void SetVertexFetchQuadsOverride(int on);

    // `ucode` is in host byte order (swap the guest's big-endian words first).
    TranslatedShader TranslateShader(ShaderStage stage, const uint32_t* ucode, size_t dwordCount);

    // The GLSL declarations every translated shader starts with (also used by
    // the host to lay out its buffers).
    const char* ShaderCommonGlsl();
}
