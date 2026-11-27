// SPDX-License-Identifier: GPL-3.0-or-later
// nfsc-android: texture packs and dumping (port_textures.h). The PNG reader has its own inflate (RFC 1951): the
// runtime links no zlib.
#ifdef __ANDROID__
#include "port_textures.h"
#include "port_mods.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace port::textures
{
    namespace
    {
        namespace fs = std::filesystem;

        Options s_opt;
        std::mutex s_mutex;  // the index, the counts
        std::unordered_map<uint64_t, fs::path> s_index;  // name -> its file (the first pack in name order wins)
        std::vector<std::string> s_packs;
        std::unordered_set<uint64_t> s_replaced;
        std::atomic<bool> s_haveFiles{ false };

        // Dumping: the queue, its thread, the names written (those already in dump/ too).
        struct DumpJob
        {
            uint64_t name;
            std::vector<uint8_t> blocks;
            uint32_t format, endian, width, height, swizzle;
        };
        std::mutex s_dumpMutex;
        std::condition_variable s_dumpCv;
        std::deque<DumpJob> s_dumpQueue;
        std::unordered_set<uint64_t> s_dumped;  // written or queued (this session and before)
        bool s_dumpThread = false;
        int s_dumpedNow = 0;

        fs::path TexturesDir() { return mods::FilesDir() / "textures"; }
        fs::path DumpDir() { return TexturesDir() / "dump"; }

        bool ParseName(const std::string& file, uint64_t& name)
        {
            if (file.size() < 16)
                return false;
            uint64_t v = 0;
            for (int i = 0; i < 16; i++)
            {
                const char c = file[size_t(i)];
                const int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
                if (d < 0)
                    return false;
                v = v << 4 | uint64_t(d);
            }
            if (file.size() > 16 && file[16] != '.' && file[16] != '_' && file[16] != '-' && file[16] != ' ')
                return false;
            name = v;
            return true;
        }

        std::string Lower(std::string s)
        {
            for (char& c : s)
                c = char(std::tolower(uint8_t(c)));
            return s;
        }

        // ---- inflate (RFC 1951), for PNG's zlib stream
        struct Bits
        {
            const uint8_t* p;
            size_t n, at = 0;
            uint32_t bit = 0, have = 0;
            bool bad = false;
            uint32_t Get(int count)
            {
                while (have < uint32_t(count))
                {
                    if (at >= n)
                    {
                        bad = true;
                        return 0;
                    }
                    bit |= uint32_t(p[at++]) << have;
                    have += 8;
                }
                const uint32_t v = bit & ((1u << count) - 1);
                bit >>= count;
                have -= uint32_t(count);
                return v;
            }
        };
        struct Huffman
        {
            uint16_t counts[16] = {};
            uint16_t symbols[320] = {};
            void Build(const uint8_t* lengths, int n)
            {
                std::fill(std::begin(counts), std::end(counts), 0);
                for (int i = 0; i < n; i++)
                    counts[lengths[i]]++;
                counts[0] = 0;
                uint16_t offs[16] = {};
                for (int i = 1; i < 16; i++)
                    offs[i] = uint16_t(offs[i - 1] + counts[i - 1]);
                for (int i = 0; i < n; i++)
                    if (lengths[i])
                        symbols[offs[lengths[i]]++] = uint16_t(i);
            }
            int Decode(Bits& b) const
            {
                int code = 0, first = 0, index = 0;
                for (int len = 1; len < 16; len++)
                {
                    code |= int(b.Get(1));
                    const int count = counts[len];
                    if (code - count < first)
                        return symbols[index + (code - first)];
                    index += count;
                    first += count;
                    first <<= 1;
                    code <<= 1;
                    if (b.bad)
                        return -1;
                }
                return -1;
            }
        };
        bool Inflate(const uint8_t* src, size_t n, std::vector<uint8_t>& out)
        {
            static const uint16_t lbase[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
            static const uint8_t lextra[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
            static const uint16_t dbase[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073,
                4097, 6145, 8193, 12289, 16385, 24577 };
            static const uint8_t dextra[30] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };
            if (n < 2 || (src[0] & 0x0F) != 8)
                return false;
            Bits b{ src + 2, n - 2 };
            for (bool last = false; !last;)
            {
                last = b.Get(1) != 0;
                const uint32_t type = b.Get(2);
                if (b.bad)
                    return false;
                if (type == 0)
                {
                    b.bit = 0, b.have = 0;
                    if (b.at + 4 > b.n)
                        return false;
                    const uint32_t len = uint32_t(b.p[b.at]) | uint32_t(b.p[b.at + 1]) << 8;
                    b.at += 4;
                    if (b.at + len > b.n)
                        return false;
                    out.insert(out.end(), b.p + b.at, b.p + b.at + len);
                    b.at += len;
                    continue;
                }
                Huffman lit, dist;
                if (type == 1)
                {
                    uint8_t l[288];
                    for (int i = 0; i < 288; i++)
                        l[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
                    lit.Build(l, 288);
                    uint8_t d[30];
                    std::fill(std::begin(d), std::end(d), 5);
                    dist.Build(d, 30);
                }
                else if (type == 2)
                {
                    const int hlit = int(b.Get(5)) + 257, hdist = int(b.Get(5)) + 1, hclen = int(b.Get(4)) + 4;
                    static const uint8_t order[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
                    uint8_t cl[19] = {};
                    for (int i = 0; i < hclen; i++)
                        cl[order[i]] = uint8_t(b.Get(3));
                    Huffman clh;
                    clh.Build(cl, 19);
                    uint8_t lens[320] = {};
                    for (int i = 0; i < hlit + hdist;)
                    {
                        const int sym = clh.Decode(b);
                        if (sym < 0)
                            return false;
                        if (sym < 16)
                            lens[i++] = uint8_t(sym);
                        else
                        {
                            int rep = 0;
                            uint8_t v = 0;
                            if (sym == 16)
                            {
                                if (i == 0)
                                    return false;
                                v = lens[i - 1];
                                rep = 3 + int(b.Get(2));
                            }
                            else if (sym == 17)
                                rep = 3 + int(b.Get(3));
                            else
                                rep = 11 + int(b.Get(7));
                            if (i + rep > hlit + hdist)
                                return false;
                            while (rep--)
                                lens[i++] = v;
                        }
                    }
                    lit.Build(lens, hlit);
                    dist.Build(lens + hlit, hdist);
                }
                else
                    return false;
                for (;;)
                {
                    const int sym = lit.Decode(b);
                    if (sym < 0 || b.bad)
                        return false;
                    if (sym < 256)
                        out.push_back(uint8_t(sym));
                    else if (sym == 256)
                        break;
                    else
                    {
                        const int li = sym - 257;
                        if (li >= 29)
                            return false;
                        const size_t len = lbase[li] + b.Get(lextra[li]);
                        const int ds = dist.Decode(b);
                        if (ds < 0 || ds >= 30)
                            return false;
                        const size_t d = dbase[ds] + b.Get(dextra[ds]);
                        if (d > out.size() || b.bad)
                            return false;
                        const size_t from = out.size() - d;
                        for (size_t k = 0; k < len; k++)
                            out.push_back(out[from + k]);
                    }
                }
            }
            return true;
        }

        // ---- the pictures, as true RGBA (R in the low byte)
        struct Rgba
        {
            uint32_t w = 0, h = 0;
            std::vector<uint32_t> px;
        };

        uint32_t Be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }
        uint32_t Le32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }

        bool ReadPng(const std::vector<uint8_t>& f, Rgba& out, std::string& why)
        {
            static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n' };
            if (f.size() < 33 || memcmp(f.data(), sig, 8) != 0)
                return why = "not a PNG", false;
            uint32_t w = 0, h = 0;
            int depth = 0, type = 0;
            std::vector<uint8_t> idat, pal, trns;
            for (size_t at = 8; at + 12 <= f.size();)
            {
                const uint32_t len = Be32(&f[at]);
                const char* tag = reinterpret_cast<const char*>(&f[at + 4]);
                if (at + 12 + size_t(len) > f.size())
                    return why = "cut short", false;
                const uint8_t* d = &f[at + 8];
                if (!memcmp(tag, "IHDR", 4) && len >= 13)
                {
                    w = Be32(d), h = Be32(d + 4), depth = d[8], type = d[9];
                    if (d[12] != 0)
                        return why = "interlaced (save it without interlacing)", false;
                }
                else if (!memcmp(tag, "PLTE", 4))
                    pal.assign(d, d + len);
                else if (!memcmp(tag, "tRNS", 4))
                    trns.assign(d, d + len);
                else if (!memcmp(tag, "IDAT", 4))
                    idat.insert(idat.end(), d, d + len);
                else if (!memcmp(tag, "IEND", 4))
                    break;
                at += 12 + size_t(len);
            }
            if (!w || !h || w > 8192 || h > 8192)
                return why = "no size, or larger than 8192", false;
            if (depth != 8 && depth != 16 && !(type == 3 && depth <= 8) && !(type == 0 && depth <= 8))
                return why = "bit depth " + std::to_string(depth), false;
            const int channels = type == 0 ? 1 : type == 2 ? 3 : type == 3 ? 1 : type == 4 ? 2 : type == 6 ? 4 : 0;
            if (!channels)
                return why = "colour type " + std::to_string(type), false;
            std::vector<uint8_t> raw;
            raw.reserve(size_t(w) * h * 4 + h);
            if (!Inflate(idat.data(), idat.size(), raw))
                return why = "its data could not be unpacked", false;
            const size_t bitsPx = size_t(channels) * depth, stride = (size_t(w) * bitsPx + 7) / 8, bpp = std::max<size_t>(1, bitsPx / 8);
            if (raw.size() < (stride + 1) * h)
                return why = "its data is short", false;
            std::vector<uint8_t> prev(stride, 0), cur(stride);
            out.w = w, out.h = h;
            out.px.assign(size_t(w) * h, 0);
            for (uint32_t y = 0; y < h; y++)
            {
                const uint8_t* line = &raw[y * (stride + 1)];
                const int filter = line[0];
                for (size_t i = 0; i < stride; i++)
                {
                    const int a = i >= bpp ? cur[i - bpp] : 0, b = prev[i], c = i >= bpp ? prev[i - bpp] : 0;
                    int v = line[1 + i];
                    switch (filter)
                    {
                    case 1: v += a; break;
                    case 2: v += b; break;
                    case 3: v += (a + b) / 2; break;
                    case 4:
                    {
                        const int p = a + b - c, pa = std::abs(p - a), pb = std::abs(p - b), pc = std::abs(p - c);
                        v += pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
                        break;
                    }
                    default: break;
                    }
                    cur[i] = uint8_t(v);
                }
                for (uint32_t x = 0; x < w; x++)
                {
                    auto sample = [&](int ch) -> uint32_t {
                        if (depth == 16)
                            return cur[(size_t(x) * channels + size_t(ch)) * 2];
                        if (depth == 8)
                            return cur[size_t(x) * channels + size_t(ch)];
                        const size_t bit = size_t(x) * depth;  // (1/2/4 bits: grey or palette)
                        const uint32_t v = (cur[bit / 8] >> (8 - depth - bit % 8)) & ((1u << depth) - 1);
                        return type == 3 ? v : v * 255u / ((1u << depth) - 1);
                    };
                    uint32_t r, g, b, a = 255;
                    if (type == 3)
                    {
                        const uint32_t i = sample(0);
                        r = i * 3 + 2 < pal.size() ? pal[i * 3] : 0, g = i * 3 + 2 < pal.size() ? pal[i * 3 + 1] : 0,
                        b = i * 3 + 2 < pal.size() ? pal[i * 3 + 2] : 0;
                        a = i < trns.size() ? trns[i] : 255;
                    }
                    else if (channels <= 2)
                    {
                        r = g = b = sample(0);
                        if (channels == 2)
                            a = sample(1);
                    }
                    else
                    {
                        r = sample(0), g = sample(1), b = sample(2);
                        if (channels == 4)
                            a = sample(3);
                    }
                    out.px[size_t(y) * w + x] = r | g << 8 | b << 16 | a << 24;
                }
                std::swap(prev, cur);
            }
            return true;
        }

        // BC1-3 blocks (little-endian, as a DDS has them) to true RGBA.
        void DecodeBc(const uint8_t* src, uint32_t w, uint32_t h, int kind, Rgba& out)
        {
            out.w = w, out.h = h;
            out.px.assign(size_t(w) * h, 0);
            const uint32_t bw = (w + 3) / 4, bh = (h + 3) / 4, bytes = kind == 1 ? 8 : 16;
            for (uint32_t by = 0; by < bh; by++)
                for (uint32_t bx = 0; bx < bw; bx++)
                {
                    const uint8_t* blk = src + (size_t(by) * bw + bx) * bytes;
                    const uint8_t* col = kind == 1 ? blk : blk + 8;
                    const uint32_t c0 = uint32_t(col[0]) | uint32_t(col[1]) << 8, c1 = uint32_t(col[2]) | uint32_t(col[3]) << 8;
                    auto rgb = [](uint32_t c, uint32_t& r, uint32_t& g, uint32_t& b) {
                        r = ((c >> 11) & 31) * 255 / 31, g = ((c >> 5) & 63) * 255 / 63, b = (c & 31) * 255 / 31;
                    };
                    uint32_t r[4], g[4], b[4], a[4] = { 255, 255, 255, 255 };
                    rgb(c0, r[0], g[0], b[0]);
                    rgb(c1, r[1], g[1], b[1]);
                    if (c0 > c1 || kind != 1)
                    {
                        r[2] = (2 * r[0] + r[1]) / 3, g[2] = (2 * g[0] + g[1]) / 3, b[2] = (2 * b[0] + b[1]) / 3;
                        r[3] = (r[0] + 2 * r[1]) / 3, g[3] = (g[0] + 2 * g[1]) / 3, b[3] = (b[0] + 2 * b[1]) / 3;
                    }
                    else
                    {
                        r[2] = (r[0] + r[1]) / 2, g[2] = (g[0] + g[1]) / 2, b[2] = (b[0] + b[1]) / 2;
                        r[3] = g[3] = b[3] = 0, a[3] = 0;
                    }
                    const uint32_t idx = Le32(col + 4);
                    uint32_t alpha[16];
                    if (kind == 2)
                        for (int i = 0; i < 16; i++)
                            alpha[i] = ((blk[i / 2] >> ((i & 1) * 4)) & 15) * 17;
                    else if (kind == 3)
                    {
                        uint32_t av[8] = { blk[0], blk[1] };
                        if (av[0] > av[1])
                            for (int i = 1; i < 7; i++)
                                av[i + 1] = ((7 - i) * av[0] + i * av[1]) / 7;
                        else
                        {
                            for (int i = 1; i < 5; i++)
                                av[i + 1] = ((5 - i) * av[0] + i * av[1]) / 5;
                            av[6] = 0, av[7] = 255;
                        }
                        uint64_t bits = 0;
                        for (int i = 0; i < 6; i++)
                            bits |= uint64_t(blk[2 + i]) << (8 * i);
                        for (int i = 0; i < 16; i++)
                            alpha[i] = av[(bits >> (3 * i)) & 7];
                    }
                    for (int i = 0; i < 16; i++)
                    {
                        const uint32_t x = bx * 4 + uint32_t(i % 4), y = by * 4 + uint32_t(i / 4);
                        if (x >= w || y >= h)
                            continue;
                        const uint32_t k = (idx >> (2 * i)) & 3;
                        const uint32_t al = kind == 1 ? a[k] : alpha[i];
                        out.px[size_t(y) * w + x] = r[k] | g[k] << 8 | b[k] << 16 | al << 24;
                    }
                }
        }

        bool ReadDds(const std::vector<uint8_t>& f, Rgba& out, std::string& why)
        {
            if (f.size() < 128 || memcmp(f.data(), "DDS ", 4) != 0)
                return why = "not a DDS", false;
            const uint32_t h = Le32(&f[12]), w = Le32(&f[16]);
            const uint32_t pfFlags = Le32(&f[80]), fourcc = Le32(&f[84]), bits = Le32(&f[88]);
            const uint32_t masks[4] = { Le32(&f[92]), Le32(&f[96]), Le32(&f[100]), Le32(&f[104]) };
            if (!w || !h || w > 8192 || h > 8192)
                return why = "no size, or larger than 8192", false;
            size_t at = 128;
            int bc = 0;
            if (pfFlags & 0x4)
            {
                uint32_t dxgi = 0;
                if (fourcc == 0x30315844)  // DX10
                {
                    if (f.size() < 148)
                        return why = "cut short", false;
                    dxgi = Le32(&f[128]);
                    at = 148;
                }
                if (fourcc == 0x31545844 || dxgi == 71 || dxgi == 72)  // DXT1, BC1
                    bc = 1;
                else if (fourcc == 0x33545844 || fourcc == 0x32545844 || dxgi == 74 || dxgi == 75)  // DXT3 (DXT2), BC2
                    bc = 2;
                else if (fourcc == 0x35545844 || fourcc == 0x34545844 || dxgi == 77 || dxgi == 78)  // DXT5 (DXT4), BC3
                    bc = 3;
                else if (dxgi == 28 || dxgi == 29 || dxgi == 87 || dxgi == 88 || dxgi == 91)
                {
                    // RGBA8 / BGRA8 (and their sRGB, BGRX)
                    const bool bgra = dxgi >= 87;
                    if (f.size() < at + size_t(w) * h * 4)
                        return why = "cut short", false;
                    out.w = w, out.h = h;
                    out.px.resize(size_t(w) * h);
                    for (size_t i = 0; i < out.px.size(); i++)
                    {
                        const uint8_t* p = &f[at + i * 4];
                        out.px[i] = bgra ? uint32_t(p[2]) | uint32_t(p[1]) << 8 | uint32_t(p[0]) << 16 | uint32_t(dxgi == 88 ? 255 : p[3]) << 24
                                         : Le32(p);
                    }
                    return true;
                }
                else
                    return why = "compression it can't read (DXT1, DXT3 or DXT5 only)", false;
                const size_t need = size_t((w + 3) / 4) * ((h + 3) / 4) * (bc == 1 ? 8 : 16);
                if (f.size() < at + need)
                    return why = "cut short", false;
                DecodeBc(&f[at], w, h, bc, out);
                return true;
            }
            if (!(pfFlags & 0x40) || (bits != 32 && bits != 24))
                return why = "a pixel format it can't read (DXT1/3/5 or 24/32-bit RGB)", false;
            const uint32_t bpp = bits / 8;
            if (f.size() < at + size_t(w) * h * bpp)
                return why = "cut short", false;
            const bool alpha = (pfFlags & 0x1) && masks[3];
            out.w = w, out.h = h;
            out.px.resize(size_t(w) * h);
            for (size_t i = 0; i < out.px.size(); i++)
            {
                const uint8_t* p = &f[at + i * bpp];
                const uint32_t v = bpp == 4 ? Le32(p) : uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16;
                uint32_t c[4];
                for (int k = 0; k < 4; k++)
                {
                    if (!masks[k] || (k == 3 && !alpha))
                    {
                        c[k] = k == 3 ? 255 : 0;
                        continue;
                    }
                    const int shift = __builtin_ctz(masks[k]);
                    const uint32_t max = masks[k] >> shift;
                    c[k] = ((v & masks[k]) >> shift) * 255 / std::max(1u, max);
                }
                out.px[i] = c[0] | c[1] << 8 | c[2] << 16 | c[3] << 24;
            }
            return true;
        }

        // True RGBA -> the image's channels (the fetch's swizzle reversed: each sampled channel's source gets it).
        uint32_t ToImage(uint32_t rgba, uint32_t swizzle)
        {
            uint32_t out = 0xFF000000u;
            bool any = false;
            for (int c = 0; c < 4; c++)
            {
                const uint32_t src = (swizzle >> (3 * c)) & 7;
                if (src > 3)
                    continue;
                any = true;
                out = (out & ~(0xFFu << (8 * src))) | (((rgba >> (8 * c)) & 0xFF) << (8 * src));
            }
            return any ? out : rgba;
        }

        void Halve(Rgba& p)
        {
            const uint32_t w = std::max(1u, p.w / 2), h = std::max(1u, p.h / 2);
            std::vector<uint32_t> o(size_t(w) * h);
            for (uint32_t y = 0; y < h; y++)
                for (uint32_t x = 0; x < w; x++)
                {
                    uint32_t sum[4] = {};
                    for (uint32_t dy = 0; dy < 2; dy++)
                        for (uint32_t dx = 0; dx < 2; dx++)
                        {
                            const uint32_t sx = std::min(p.w - 1, x * 2 + dx), sy = std::min(p.h - 1, y * 2 + dy);
                            const uint32_t v = p.px[size_t(sy) * p.w + sx];
                            for (int k = 0; k < 4; k++)
                                sum[k] += (v >> (8 * k)) & 0xFF;
                        }
                    o[size_t(y) * w + x] = (sum[0] + 2) / 4 | ((sum[1] + 2) / 4) << 8 | ((sum[2] + 2) / 4) << 16 | ((sum[3] + 2) / 4) << 24;
                }
            p.w = w, p.h = h;
            p.px.swap(o);
        }

        bool ReadFile(const fs::path& path, std::vector<uint8_t>& out)
        {
            std::ifstream in(path, std::ios::binary);
            if (!in)
                return false;
            in.seekg(0, std::ios::end);
            const auto n = in.tellg();
            if (n <= 0 || n > (256ll << 20))
                return false;
            out.resize(size_t(n));
            in.seekg(0);
            in.read(reinterpret_cast<char*>(out.data()), n);
            return bool(in);
        }

        // ---- dumping
        void PutLe32(std::vector<uint8_t>& v, size_t at, uint32_t x)
        {
            v[at] = uint8_t(x), v[at + 1] = uint8_t(x >> 8), v[at + 2] = uint8_t(x >> 16), v[at + 3] = uint8_t(x >> 24);
        }
        void Swap(std::vector<uint8_t>& b, uint32_t endian)
        {
            switch (endian)
            {
            case 1:  // 8in16
                for (size_t i = 0; i + 1 < b.size(); i += 2)
                    std::swap(b[i], b[i + 1]);
                break;
            case 2:  // 8in32
                for (size_t i = 0; i + 3 < b.size(); i += 4)
                {
                    std::swap(b[i], b[i + 3]);
                    std::swap(b[i + 1], b[i + 2]);
                }
                break;
            case 3:  // 16in32
                for (size_t i = 0; i + 3 < b.size(); i += 4)
                {
                    std::swap(b[i], b[i + 2]);
                    std::swap(b[i + 1], b[i + 3]);
                }
                break;
            default: break;
            }
        }
        void WriteDump(DumpJob& j)
        {
            Swap(j.blocks, j.endian);
            std::vector<uint8_t> h(128, 0);
            memcpy(h.data(), "DDS ", 4);
            const bool bc = j.format != 6;
            PutLe32(h, 4, 124);
            PutLe32(h, 8, 0x1 | 0x2 | 0x4 | 0x1000 | (bc ? 0x80000 : 0x8));  // caps, height, width, pixel format, linear size / pitch
            PutLe32(h, 12, j.height);
            PutLe32(h, 16, j.width);
            PutLe32(h, 20, bc ? uint32_t(j.blocks.size()) : j.width * 4);
            PutLe32(h, 28, 1);  // levels
            PutLe32(h, 76, 32);
            if (bc)
            {
                PutLe32(h, 80, 0x4);
                PutLe32(h, 84, j.format == 18 ? 0x31545844 : j.format == 19 ? 0x33545844 : 0x35545844);
            }
            else
            {
                // The masks that show the true colours: each sampled channel's byte of the image.
                uint32_t m[4] = {};
                for (int c = 0; c < 4; c++)
                {
                    const uint32_t src = (j.swizzle >> (3 * c)) & 7;
                    m[c] = src < 4 ? 0xFFu << (8 * src) : 0;
                }
                if (!m[0] && !m[1] && !m[2])
                    m[0] = 0xFF, m[1] = 0xFF00, m[2] = 0xFF0000, m[3] = 0xFF000000u;
                PutLe32(h, 80, 0x40 | (m[3] ? 0x1 : 0));
                PutLe32(h, 88, 32);
                for (int c = 0; c < 4; c++)
                    PutLe32(h, size_t(92 + 4 * c), m[c]);
            }
            PutLe32(h, 108, 0x1000);
            std::error_code ec;
            fs::create_directories(DumpDir(), ec);
            const fs::path out = DumpDir() / (Name16(j.name) + ".dds");
            if (FILE* f = fopen(out.string().c_str(), "wb"))
            {
                fwrite(h.data(), 1, h.size(), f);
                fwrite(j.blocks.data(), 1, j.blocks.size(), f);
                fclose(f);
                std::lock_guard lock(s_mutex);
                s_dumpedNow++;
            }
        }
        void DumpThread()
        {
            for (;;)
            {
                DumpJob j;
                {
                    std::unique_lock lock(s_dumpMutex);
                    s_dumpCv.wait(lock, [] { return !s_dumpQueue.empty(); });
                    j = std::move(s_dumpQueue.front());
                    s_dumpQueue.pop_front();
                }
                WriteDump(j);
            }
        }
        void ReadDumped()
        {
            static bool done = false;
            if (done)
                return;
            done = true;
            std::error_code ec;
            for (auto& e : fs::directory_iterator(DumpDir(), ec))
            {
                uint64_t n;
                if (ParseName(e.path().filename().string(), n))
                    s_dumped.insert(n);
            }
        }
    }

    size_t Picture::Bytes() const
    {
        size_t n = 0;
        for (const auto& l : levels)
            n += l.size() * 4;
        return n;
    }

    Options& Opt() { return s_opt; }

    std::string Name16(uint64_t name)
    {
        char b[20];
        snprintf(b, sizeof(b), "%016llx", (unsigned long long)name);
        return b;
    }

    bool Supported(uint32_t format) { return format == 18 || format == 19 || format == 20 || format == 6; }

    bool Dumping() { return s_opt.dump; }
    bool Active() { return s_opt.dump || (s_opt.packs && s_haveFiles.load(std::memory_order_relaxed)); }

    uint64_t Name(const uint8_t* p, size_t n, uint32_t format, uint32_t width, uint32_t height)
    {
        // Four lanes of a multiply-xorshift over 8-byte words (as the renderer's page hashes), then mixed.
        uint64_t h[4] = { 0x9E3779B97F4A7C15ull ^ n, uint64_t(format) << 32 | width, uint64_t(height), 0xC2B2AE3D27D4EB4Full };
        size_t i = 0;
        for (; i + 32 <= n; i += 32)
            for (int lane = 0; lane < 4; lane++)
            {
                uint64_t w;
                memcpy(&w, p + i + lane * 8, 8);
                h[lane] = (h[lane] ^ w) * 0x9E3779B97F4A7C15ull;
                h[lane] ^= h[lane] >> 29;
            }
        for (; i < n; i++)
            h[0] = (h[0] ^ p[i]) * 0x100000001B3ull;
        uint64_t out = 0x27D4EB2F165667C5ull;
        for (uint64_t v : h)
        {
            out = (out ^ v) * 0xFF51AFD7ED558CCDull;
            out ^= out >> 33;
        }
        return out;
    }

    void Rescan()
    {
        std::unordered_map<uint64_t, fs::path> index;
        std::vector<std::string> packs;
        std::error_code ec;
        std::vector<fs::path> dirs;
        for (auto& e : fs::directory_iterator(TexturesDir(), ec))
            if (e.is_directory(ec) && Lower(e.path().filename().string()) != "dump")
                dirs.push_back(e.path());
        std::sort(dirs.begin(), dirs.end());
        int files = 0;
        for (const fs::path& d : dirs)
        {
            int here = 0;
            for (auto it = fs::recursive_directory_iterator(d, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
            {
                if (!it->is_regular_file(ec))
                    continue;
                const std::string ext = Lower(it->path().extension().string());
                uint64_t n;
                if ((ext == ".dds" || ext == ".png") && ParseName(it->path().filename().string(), n) && index.emplace(n, it->path()).second)
                    here++;
            }
            packs.push_back(d.filename().string());
            files += here;
            fprintf(stderr, "[textures] pack \"%s\": %d textures\n", d.filename().string().c_str(), here);
        }
        std::lock_guard lock(s_mutex);
        s_index.swap(index);
        s_packs.swap(packs);
        s_haveFiles = !s_index.empty();
        (void)files;
    }

    std::shared_ptr<const Picture> Find(uint64_t name, uint32_t width, uint32_t height, uint32_t swizzle, bool half)
    {
        if (!s_opt.packs)
            return nullptr;
        fs::path path;
        {
            std::lock_guard lock(s_mutex);
            auto it = s_index.find(name);
            if (it == s_index.end())
                return nullptr;
            path = it->second;
        }
        std::vector<uint8_t> file;
        Rgba rgba;
        std::string why;
        const bool png = Lower(path.extension().string()) == ".png";
        if (!ReadFile(path, file))
            why = "it could not be read";
        else if (png ? !ReadPng(file, rgba, why) : !ReadDds(file, rgba, why))
            ;
        if (!why.empty())
        {
            fprintf(stderr, "[textures] %s: not used (%s)\n", path.string().c_str(), why.c_str());
            std::lock_guard lock(s_mutex);
            s_index.erase(name);  // (once: the log says it)
            return nullptr;
        }
        // Half (the option, only a picture at least twice the game's: it stays at least its size; or the low-end mode's
        // top level left out).
        if ((s_opt.half && rgba.w >= width * 2 && rgba.h >= height * 2) || half)
            Halve(rgba);
        auto pic = std::make_shared<Picture>();
        pic->width = rgba.w, pic->height = rgba.h;
        for (uint32_t& v : rgba.px)
            v = ToImage(v, swizzle);
        pic->levels.push_back(rgba.px);
        while (rgba.w > 1 || rgba.h > 1)
        {
            Halve(rgba);
            pic->levels.push_back(rgba.px);
        }
        fprintf(stderr, "[textures] %s: %ux%u for the game's %ux%u (%zu levels)\n", path.filename().string().c_str(), pic->width, pic->height,
            width, height, pic->levels.size());
        return pic;
    }

    void Replaced(uint64_t name)
    {
        std::lock_guard lock(s_mutex);
        s_replaced.insert(name);
    }

    void Dump(uint64_t name, std::vector<uint8_t>&& blocks, uint32_t format, uint32_t endian, uint32_t width, uint32_t height,
        uint32_t swizzle)
    {
        if (!s_opt.dump || !Supported(format))
            return;
        std::lock_guard lock(s_dumpMutex);
        ReadDumped();
        if (!s_dumped.insert(name).second || s_dumpQueue.size() > 256)
            return;
        s_dumpQueue.push_back({ name, std::move(blocks), format, endian, width, height, swizzle });
        if (!s_dumpThread)
        {
            s_dumpThread = true;
            std::thread(DumpThread).detach();
        }
        s_dumpCv.notify_one();
    }

    Counts Stats()
    {
        std::lock_guard lock(s_mutex);
        Counts c;
        c.packs = int(s_packs.size());
        c.files = int(s_index.size());
        c.replaced = int(s_replaced.size());
        c.dumped = s_dumpedNow;
        for (const std::string& p : s_packs)
            c.names += (c.names.empty() ? "" : ", ") + p;
        return c;
    }
}
#endif
