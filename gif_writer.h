// Marxify - minimal, dependency-free GIF89a encoder.
//
// A global palette is quantized with median cut and every frame is stored as
// an 8-bit index buffer, which is what the morphing animation produces anyway
// (all frames are permutations of the same source pixels).
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace marxify {

struct Rgb {
    uint8_t r, g, b;
};

inline int channelOf(uint32_t c, int ch)
{
    return (int)((c >> (16 - 8 * ch)) & 0xFFu);
}

// ---------------------------------------------------------------------------
// Median cut quantization
// ---------------------------------------------------------------------------

struct ColorBox {
    size_t begin = 0, end = 0;
    size_t count = 0;
    int lo[3] = {255, 255, 255};
    int hi[3] = {0, 0, 0};
};

inline ColorBox makeBox(const std::vector<uint32_t>& colors, size_t begin, size_t end)
{
    ColorBox box;
    box.begin = begin;
    box.end = end;
    box.count = end - begin;
    for (size_t i = begin; i < end; ++i) {
        for (int ch = 0; ch < 3; ++ch) {
            int v = channelOf(colors[i], ch);
            box.lo[ch] = std::min(box.lo[ch], v);
            box.hi[ch] = std::max(box.hi[ch], v);
        }
    }
    return box;
}

// Returns at least one palette entry, never more than maxColors.
inline std::vector<Rgb> buildPalette(std::vector<uint32_t> colors, size_t maxColors)
{
    if (colors.empty())
        colors.push_back(0);
    if (maxColors < 2)
        maxColors = 2;
    if (maxColors > 256)
        maxColors = 256;

    std::vector<ColorBox> boxes;
    boxes.push_back(makeBox(colors, 0, colors.size()));

    while (boxes.size() < maxColors) {
        int pick = -1, pickCh = 0;
        long bestScore = 0;
        for (size_t i = 0; i < boxes.size(); ++i) {
            if (boxes[i].end - boxes[i].begin < 2)
                continue;
            for (int ch = 0; ch < 3; ++ch) {
                long range = boxes[i].hi[ch] - boxes[i].lo[ch];
                if (range <= 0)
                    continue;
                long score = range * (long)boxes[i].count;
                if (score > bestScore) {
                    bestScore = score;
                    pick = (int)i;
                    pickCh = ch;
                }
            }
        }
        if (pick < 0)
            break;  // everything left is a single color

        ColorBox box = boxes[pick];
        std::sort(colors.begin() + box.begin, colors.begin() + box.end,
                  [pickCh](uint32_t a, uint32_t b) {
                      int ca = channelOf(a, pickCh), cb = channelOf(b, pickCh);
                      if (ca != cb)
                          return ca < cb;
                      return a < b;  // deterministic
                  });
        size_t mid = box.begin + (box.end - box.begin) / 2;
        boxes[pick] = makeBox(colors, box.begin, mid);
        boxes.push_back(makeBox(colors, mid, box.end));
    }

    std::vector<Rgb> palette;
    palette.reserve(boxes.size() + 1);
    for (const ColorBox& box : boxes) {
        double r = 0, g = 0, b = 0;
        for (size_t i = box.begin; i < box.end; ++i) {
            r += channelOf(colors[i], 0);
            g += channelOf(colors[i], 1);
            b += channelOf(colors[i], 2);
        }
        double n = (double)std::max<size_t>(1, box.end - box.begin);
        palette.push_back(Rgb{(uint8_t)(r / n + 0.5), (uint8_t)(g / n + 0.5), (uint8_t)(b / n + 0.5)});
    }
    if (palette.empty())
        palette.push_back(Rgb{0, 0, 0});
    // Two entries minimum keeps the GIF code size valid.
    while (palette.size() < 2)
        palette.push_back(Rgb{0, 0, 0});
    return palette;
}

inline int nearestPaletteEntry(const std::vector<Rgb>& palette, uint32_t color)
{
    int r = channelOf(color, 0), g = channelOf(color, 1), b = channelOf(color, 2);
    int best = 0;
    long bestDist = 1L << 30;
    for (size_t i = 0; i < palette.size(); ++i) {
        long dr = r - (int)palette[i].r, dg = g - (int)palette[i].g, db = b - (int)palette[i].b;
        long d = dr * dr * 2 + dg * dg * 3 + db * db;
        if (d < bestDist) {
            bestDist = d;
            best = (int)i;
        }
    }
    return best;
}

// ---------------------------------------------------------------------------
// LZW / sub-block bit packing
// ---------------------------------------------------------------------------

class GifBitWriter {
public:
    explicit GifBitWriter(std::vector<uint8_t>& out) : out_(out) {}

    void write(int code, int bits)
    {
        acc_ |= (uint32_t)code << nbits_;
        nbits_ += bits;
        while (nbits_ >= 8) {
            pushByte((uint8_t)(acc_ & 0xFF));
            acc_ >>= 8;
            nbits_ -= 8;
        }
    }

    void finish()
    {
        if (nbits_ > 0) {
            pushByte((uint8_t)(acc_ & 0xFF));
            acc_ = 0;
            nbits_ = 0;
        }
        flushBlock();
        out_.push_back(0x00);  // block terminator
    }

private:
    void pushByte(uint8_t b)
    {
        block_.push_back(b);
        if (block_.size() == 255)
            flushBlock();
    }

    void flushBlock()
    {
        if (block_.empty())
            return;
        out_.push_back((uint8_t)block_.size());
        out_.insert(out_.end(), block_.begin(), block_.end());
        block_.clear();
    }

    std::vector<uint8_t>& out_;
    std::vector<uint8_t> block_;
    uint32_t acc_ = 0;
    int nbits_ = 0;
};

// Emits the LZW code stream for one frame (sub-blocks included).
// The dictionary is a flat lookup table indexed by (prefix << 8 | byte), so
// lookups are O(1) and no hashing is needed.
inline void lzwEncode(const std::vector<uint8_t>& indices, int minCodeSize, std::vector<uint8_t>& out)
{
    const int clearCode = 1 << minCodeSize;
    const int endCode = clearCode + 1;

    static std::vector<int32_t> table(1u << 20, -1);
    std::fill(table.begin(), table.end(), -1);

    GifBitWriter bw(out);
    int codeSize = minCodeSize + 1;
    bw.write(clearCode, codeSize);

    int next = clearCode + 2;
    int prefix = -1;
    for (size_t i = 0; i < indices.size(); ++i) {
        uint8_t c = indices[i];
        if (prefix < 0) {
            prefix = c;
            continue;
        }
        uint32_t key = ((uint32_t)prefix << 8) | c;
        int32_t found = table[key];
        if (found >= 0) {
            prefix = found;
            continue;
        }
        bw.write(prefix, codeSize);
        if (next < 4096) {
            table[key] = next;
            ++next;
            // The decoder builds its table one entry behind the encoder, so
            // the code width grows once past (not when reaching) 2^codeSize.
            if (next > (1 << codeSize) && codeSize < 12)
                ++codeSize;
        } else {
            bw.write(clearCode, codeSize);
            std::fill(table.begin(), table.end(), -1);
            next = clearCode + 2;
            codeSize = minCodeSize + 1;
        }
        prefix = c;
    }
    if (prefix >= 0)
        bw.write(prefix, codeSize);
    bw.write(endCode, codeSize);
    bw.finish();
}

// ---------------------------------------------------------------------------
// GIF89a container
// ---------------------------------------------------------------------------

inline void put16(std::vector<uint8_t>& out, int value)
{
    out.push_back((uint8_t)(value & 0xFF));
    out.push_back((uint8_t)((value >> 8) & 0xFF));
}

struct GifFrame {
    std::vector<uint8_t> indices;
    int delayCs = 8;
};

// Writes an animated GIF with a global color table. All frames must be
// palette-size bytes long (w * h). Returns false when the file cannot be
// written.
inline bool writeGif(const std::wstring& path, int w, int h, const std::vector<Rgb>& paletteIn,
                     const std::vector<GifFrame>& frames, int loopCount = 0)
{
    if (w <= 0 || h <= 0 || w > 65535 || h > 65535)
        return false;

    // Pad the palette to a power of two, between 2 and 256 entries.
    size_t palSize = 2;
    int tableBits = 1;
    while (palSize < paletteIn.size() && palSize < 256) {
        palSize <<= 1;
        ++tableBits;
    }
    std::vector<Rgb> palette = paletteIn;
    palette.resize(palSize, Rgb{0, 0, 0});

    std::vector<uint8_t> header;
    const char* sig = "GIF89a";
    header.insert(header.end(), sig, sig + 6);
    put16(header, w);
    put16(header, h);
    header.push_back((uint8_t)(0x80 | 0x70 | (tableBits - 1)));  // GCT present, 8 bit color res
    header.push_back(0);                                          // background index
    header.push_back(0);                                          // pixel aspect ratio
    for (const Rgb& c : palette) {
        header.push_back(c.r);
        header.push_back(c.g);
        header.push_back(c.b);
    }

    // NETSCAPE loop extension
    const char* app = "NETSCAPE2.0";
    header.push_back(0x21);
    header.push_back(0xFF);
    header.push_back(0x0B);
    header.insert(header.end(), app, app + 11);
    header.push_back(0x03);
    header.push_back(0x01);
    put16(header, loopCount);
    header.push_back(0x00);

    FILE* f = _wfopen(path.c_str(), L"wb");
    if (!f)
        return false;

    bool ok = fwrite(header.data(), 1, header.size(), f) == header.size();

    const int minCodeSize = (int)std::max(2, tableBits);
    std::vector<uint8_t> buf;
    for (const GifFrame& frame : frames) {
        if (!ok)
            break;
        if (frame.indices.size() != (size_t)w * (size_t)h) {
            ok = false;
            break;
        }
        buf.clear();
        // Graphic control extension
        buf.push_back(0x21);
        buf.push_back(0xF9);
        buf.push_back(0x04);
        buf.push_back(0x04);  // disposal = 1 (do not dispose)
        put16(buf, std::max(1, frame.delayCs));
        buf.push_back(0);     // transparent color index (unused)
        buf.push_back(0x00);
        // Image descriptor
        buf.push_back(0x2C);
        put16(buf, 0);
        put16(buf, 0);
        put16(buf, w);
        put16(buf, h);
        buf.push_back(0x00);  // no local color table, not interlaced
        buf.push_back((uint8_t)minCodeSize);
        lzwEncode(frame.indices, minCodeSize, buf);
        ok = fwrite(buf.data(), 1, buf.size(), f) == buf.size();
    }

    if (fclose(f) != 0)
        ok = false;
    return ok;
}

}  // namespace marxify
