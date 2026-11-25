// SpeedBreaker runtime. GPL-3.0-or-later (see COPYING).
//
// Android port, round 2 of the shader translator (NFS: Carbon): the heaviest shaders in a form written by hand, by
// hash (gpu::HandWritten, applied to the translated GLSL right after translation).
//
// Two kinds:
//  - Plain products (kPlain): shaders reviewed one by one whose remaining Shader Model 3 multiplies (+-0 * anything =
//    +0, kept by the smart translation wherever an operand may be infinite or NaN) can't change a pixel: their
//    infinities only come from rsq of a vector's own length (zero only at the light's or the eye's exact position),
//    log2 of a saturated value times one of the compiler's literal exponents (never 0: exp2(-inf) = 0 either way),
//    or rcp of a value bounded away from zero. In those the products, dot products and max/min are the GPU's own
//    (the PC version of the game runs the same HLSL with IEEE products on every D3D9 card).
//  - Bodies (kBodies): the shader's main() written out, same arithmetic in the same order, with named values instead
//    of the Xenos registers.
//
// NFSMW_HAND=0: none (the translation as is); NFSMW_HAND=<hex hash>[,...]: only those; NFSMW_HAND=plain: the plain
// products only, no bodies. Only at TranslatorLevel() 2 (NFSMW_SHD_AB alternates it with the first round's forms).
#include "shader_translator.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace gpu
{
    namespace
    {
        struct Plain
        {
            uint64_t hash;
            const char* what;
            bool keepOneSided = false;  // the products with one dubious operand stay as translated (xmulL, dp*L)
        };
        // Reviewed: every product left exact by the smart translation, and the constants the game gives them
        // (NFSMW_DUMP_CONSTS in the city and in races).
        const Plain kPlain[] = {
            { 0x9b7908b2f597f677ull, "the world with the headlights (IDI_WORLD_FX)" },
            { 0xbb1c385dbe85c814ull, "the world, reflective (road, wet)" },
            { 0x970c91c7ae871559ull, "the world, normal-mapped" },
            // The cars' paint: plain products everywhere changed its reflections (up to 15/255 on the player's car,
            // Anbernic, paused city): some of its one-sided products do meet an infinity; those stay exact.
            { 0x0ea0a34832cf8dacull, "the cars' paint (IDI_CAR_FX)", true },
            { 0x57985606d24aec27ull, "the world, three maps", true },
            { 0x54de4effc6d9dc25ull, "the world, reflective with its cube map", true },
            { 0xecaa77d5ae144106ull, "the world, four maps (loops)", true },
        };

        struct Body
        {
            uint64_t hash;
            ShaderStage stage;
            const char* glsl;  // a PS: main()'s body after the interpolators are copied to r[], up to the alpha test
        };

        // ps_9b7908b2f597f677: the world lit by the player's two headlights, the PC's IDI_WORLD_FX "shader 6"
        // (cavWorldHeadlight*). Interpolators: r[0] texture coordinates (.w its LOD), r[1] the normal, r[2] the world
        // position, r[3] the vertex colour, r[4].x the fog. The constants as the 360 build lays them out (the PC's
        // names): c0/c1 cavWorldHeadlightDirection, c2/c3 cavWorldHeadlightPosition, c4/c5
        // cavWorldHeadlightUpDirection, c6-c8 cmWorldMatTranspose, c9 cvFogColour, c10 cfFogEnable (the headlights'
        // strength), c11-c13 the compiler's literals (c11.xy 2.7 0; c12 2 -0.4 1 2.47; c13 14 3.5 3.7 1/235).
        const char* const kPs9b79 = R"(
    // (written by hand: gpu/shader_hand.cpp)
    vec4 tc = r[0], nrm = r[1], wpos = r[2], vcol = r[3];
    float fog = r[4].x;
    vec4 c0 = u.c[256u + 0u], c1 = u.c[256u + 1u], c2 = u.c[256u + 2u], c3 = u.c[256u + 3u], c4 = u.c[256u + 4u];
    vec4 c5 = u.c[256u + 5u], c6 = u.c[256u + 6u], c7 = u.c[256u + 7u], c8 = u.c[256u + 8u], c9 = u.c[256u + 9u];
    vec4 c10 = u.c[256u + 10u], c11 = u.c[256u + 11u], c12 = u.c[256u + 12u], c13 = u.c[256u + 13u];
    vec4 diffuse = texture(t2d_0, tc.xy, tc.w + fetchLodBias(0u));
    // To each headlight (components in the 360 compiler's .zxy order).
    vec3 to0 = -wpos.zxy + c2.zxy;
    vec3 to1 = -wpos.zxy + c3.zxy;
    float alpha = diffuse.w * vcol.w;
    float len1Sq = dot(to1, to1);
    // The normal in world space, as .wzy of the 360's register (n.x, n.y, n.z = nw.z, nw.y, nw.x below).
    vec3 nw = nrm.y * c7.zyx;
    nw = vec3(nrm.x * c6.x + nw.z, nrm.x * c6.z + nw.x, nrm.x * c6.y + nw.y);
    nw = vec3(nrm.z * c8.y + nw.z, nrm.z * c8.x + nw.x, nrm.z * c8.z + nw.y);
    float len0Sq = dot(to0, to0);
    float rsq1 = inversesqrt(abs(len1Sq));
    vec3 dir1 = rsq1 * to1.zxy;                       // .x .y .z = to1 z x y
    float rsq0 = inversesqrt(abs(len0Sq));
    vec3 dir0 = rsq0 * to0.zxy;                       // .x .y .z = to0 z x y
    float spot0 = clamp(dot(dir0.yzx, -c0.zxy), 0.0, 1.0);
    float up0 = dot(dir0.yzx, c4.zxy);
    float up1 = dot(dir1.yzx, c5.zxy);
    float spot1 = clamp(dot(dir1.yzx, -c1.zxy), 0.0, 1.0);
    float nDotL0 = dot(dir0.yzx, nw.zyx);
    float dist0 = sqrt(abs(len0Sq));
    float nDotL1 = dot(dir1.yzx, nw.zyx);
    float dist1 = sqrt(abs(len1Sq));
    nDotL0 = min(abs(nDotL0), c12.z);
    nDotL1 = min(abs(nDotL1), c12.z);
    float logSpot1 = log2(spot1);
    vec2 side = -abs(vec2(up0, up1)) + c12.z;
    float logSpot0 = log2(spot0);
    vec4 e = vec4(logSpot1, dist0, dist1, logSpot0) * c13.zwwz;
    float fall1 = clamp(-e.z + c12.z, 0.0, 1.0);
    float fall0 = clamp(-e.y + c12.z, 0.0, 1.0);
    float up = clamp(nrm.z, 0.0, 1.0);
    float fall0Sq = fall0 * fall0;
    float logUp = log2(up);
    vec3 sq = vec3(side.x, side.y, fall1) * vec3(side.x, side.y, fall1);
    float pow1 = exp2(e.x);
    vec2 band = clamp(sq.xy * side + c12.y, 0.0, 1.0);
    vec2 g = vec2(logUp, sq.z) * c13.xy;
    float pow0 = exp2(e.w);
    float g0 = fall0Sq * c13.y;
    float sky = exp2(g.x);
    sky = sky * c12.x + c12.z;
    vec2 lit = vec2(pow1, pow0) * vec2(g.y, g0);
    lit = max(lit.yx, c11.y);
    lit = min(lit, c11.x);
    vec2 l = vec2(lit.y * nDotL1, lit.x * nDotL0);
    l = l * sky;
    l = l.yx * c12.w;
    float fogKeep = c12.z + -fog;
    float head = dot(l, band) + c11.y;
    head = max(head, c11.y);
    vec3 fogPart = vec3(c9.x * fogKeep, c9.y * fogKeep, 0.0);
    head = min(head, c12.x);
    vec3 col = head * c10.x + vcol.xzy;
    col = col.zxy * diffuse.yxz;
    fogPart.z = c9.z * fogKeep;
    o_color[0] = vec4(col.yxz * fog + fogPart, alpha);
)";

        const Body kBodies[] = {
            { 0x9b7908b2f597f677ull, ShaderStage::Pixel, kPs9b79 },
        };

        // Plain products in place of the smart translation's SM3 helpers, for main() (the helpers above it keep theirs).
        const char* const kPlainOneSided = R"(
#define xmulL(a, b) ((a) * (b))
#define dp4L(a, b) dot(a, b)
#define dp3L(a, b) dot((a).xyz, (b).xyz)
#define dp2L(a, b) dot((a).xy, (b).xy)
)";
        const char* const kPlainMacros = R"(
// Plain products (gpu/shader_hand.cpp: reviewed, no 0 * infinity in this shader).
#define xmul(a, b) ((a) * (b))
#define dp4(a, b) dot(a, b)
#define dp3(a, b) dot((a).xyz, (b).xyz)
#define dp2add(a, b, c) (dot((a).xy, (b).xy) + (c).x)
#define vmax(a, b) max(a, b)
#define vmin(a, b) min(a, b)
#define smax(a, b) max(a, b)
#define smin(a, b) min(a, b)
)";

        // NFSMW_HAND: -1 off, 0 all, 1 plain only; the hashes when a list.
        struct Setting
        {
            int mode = 0;
            std::vector<uint64_t> only;
        };
        Setting ParseSetting(const char* v)
        {
                Setting out;
                if (!v || !*v || std::strcmp(v, "1") == 0)
                    return out;
                if (std::strcmp(v, "0") == 0)
                    out.mode = -1;
                else if (std::strcmp(v, "plain") == 0)
                    out.mode = 1;
                else
                    for (const char* p = v; *p;)
                    {
                        char* end = nullptr;
                        out.only.push_back(std::strtoull(p, &end, 16));
                        p = (end && *end == ',') ? end + 1 : (end && *end ? end : p + std::strlen(p));
                    }
                return out;
        }
        std::mutex s_overrideMutex;
        bool s_overridden = false;
        Setting s_override;
        Setting HandSetting()
        {
            {
                std::lock_guard lock(s_overrideMutex);
                if (s_overridden)
                    return s_override;
            }
            static const Setting s = ParseSetting(std::getenv("NFSMW_HAND"));
            return s;
        }

        void LogOnce(uint64_t hash, ShaderStage stage, const char* how, const char* what)
        {
            static std::mutex m;
            static std::set<uint64_t> done;
            std::lock_guard lock(m);
            if (done.insert(hash ^ (uint64_t(stage) << 63)).second)
                fprintf(stderr, "[shaders] %s_%016llx: %s (%s)\n", stage == ShaderStage::Vertex ? "vs" : "ps", (unsigned long long)hash, how, what);
        }
    }

    void SetHandOverride(const std::string& spec)
    {
        std::lock_guard lock(s_overrideMutex);
        s_overridden = !spec.empty();
        s_override = ParseSetting(spec.c_str());
    }

    bool HandWritten(uint64_t hash, ShaderStage stage, std::string& glsl)
    {
        const Setting s = HandSetting();
        if (s.mode < 0 || TranslatorLevel() < 2 || !SmartXmulActive())
            return false;
        if (!s.only.empty() && std::find(s.only.begin(), s.only.end(), hash) == s.only.end())
            return false;
        const Plain* plain = nullptr;
        for (const Plain& p : kPlain)
            if (p.hash == hash)
                plain = &p;
        const Body* body = nullptr;
        if (s.mode == 0)
            for (const Body& b : kBodies)
                if (b.hash == hash && b.stage == stage)
                    body = &b;
        if (!plain && !body)
            return false;
        const char* entry = stage == ShaderStage::Vertex ? "void runVertex(uint logicalIndex)\n{" : "void main()\n{";
        const size_t mainAt = glsl.find(entry);
        if (mainAt == std::string::npos)
            return false;
        bool changed = false;
        if (body && stage == ShaderStage::Pixel)
        {
            // From after the interpolators' copies (the last is #ifdef IN15 ... #endif) to the alpha test.
            const char* const lastIn = "#ifdef IN15\n    r[15] = i_i15;\n#endif\n";
            const size_t from = glsl.find(lastIn, mainAt);
            const size_t to = glsl.find("#ifdef ALPHA_TEST", mainAt);
            if (from != std::string::npos && to != std::string::npos && to > from)
            {
                glsl.replace(from + std::strlen(lastIn), to - from - std::strlen(lastIn), body->glsl);
                changed = true;
                LogOnce(hash, stage, "written by hand", plain ? plain->what : "");
            }
        }
        if (plain)
        {
            glsl.insert(glsl.find(entry), std::string(kPlainMacros) + (plain->keepOneSided ? "" : kPlainOneSided));
            if (!changed)
                LogOnce(hash, stage, "plain products", plain->what);
            changed = true;
        }
        return changed;
    }
}
