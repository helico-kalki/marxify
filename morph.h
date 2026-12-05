// Marxify - image loading and the "arrange pixels by brightness" morph.
//
// The effect: every source pixel travels from its own place to the place where
// a pixel of the same brightness rank sits in the target picture. Sorted by
// brightness, the source picture therefore rearranges itself into the target
// picture, keeping its own colors.
#pragma once

#include <windows.h>
#include <gdiplus.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "gif_writer.h"

namespace marxify {

struct Raster {
    int w = 0, h = 0;
    std::vector<uint32_t> px;  // 0x00RRGGBB
    bool ok() const { return w > 0 && h > 0 && px.size() == (size_t)w * h; }
};

inline double luma(uint32_t c)
{
    return 0.299 * channelOf(c, 0) + 0.587 * channelOf(c, 1) + 0.114 * channelOf(c, 2);
}

// Loads any format GDI+ can decode and optionally scales it to w x h.
inline Raster loadRaster(const std::wstring& path, int scaleW, int scaleH)
{
    Raster out;
    Gdiplus::Bitmap bmp(path.c_str());
    if (bmp.GetLastStatus() != Gdiplus::Ok)
        return out;

    int natW = (int)bmp.GetWidth();
    int natH = (int)bmp.GetHeight();
    if (natW <= 0 || natH <= 0)
        return out;

    int w = scaleW > 0 ? scaleW : natW;
    int h = scaleH > 0 ? scaleH : natH;

    Gdiplus::Bitmap canvas(w, h, PixelFormat32bppARGB);
    if (canvas.GetLastStatus() != Gdiplus::Ok)
        return out;
    {
        Gdiplus::Graphics g(&canvas);
        g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
        g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
        g.DrawImage(&bmp, 0, 0, w, h);
    }

    Gdiplus::Rect rect(0, 0, w, h);
    Gdiplus::BitmapData data;
    if (canvas.LockBits(&rect, Gdiplus::ImageLockModeRead, PixelFormat32bppARGB, &data) != Gdiplus::Ok)
        return out;

    out.w = w;
    out.h = h;
    out.px.resize((size_t)w * h);
    for (int y = 0; y < h; ++y) {
        const uint8_t* row = (const uint8_t*)data.Scan0 + (size_t)y * data.Stride;
        for (int x = 0; x < w; ++x) {
            uint8_t b = row[x * 4 + 0], g = row[x * 4 + 1], r = row[x * 4 + 2];
            out.px[(size_t)y * w + x] = ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
        }
    }
    canvas.UnlockBits(&data);
    return out;
}

struct MorphPlan {
    int w = 0, h = 0;
    size_t n = 0;
    std::vector<Rgb> palette;
    std::vector<uint8_t> palSorted;  // brightness rank -> palette index
    std::vector<int> startPix;       // brightness rank -> pixel index in source
    std::vector<int> endPix;         // brightness rank -> pixel index in target
    std::vector<uint8_t> sourceIdx;  // source pixel index -> palette index
    std::vector<uint8_t> finalIdx;   // destination pixel index -> palette index

    bool ok() const { return n > 0 && w > 0 && h > 0; }
};

// src is used as geometry and color source, dst (already scaled to src size)
// only supplies brightness.
inline bool buildPlan(const Raster& src, const Raster& dst, MorphPlan& plan)
{
    if (!src.ok() || !dst.ok() || src.w != dst.w || src.h != dst.h)
        return false;

    const size_t n = (size_t)src.w * src.h;
    const int w = src.w, h = src.h;

    // Global palette from the source colors. Every frame of the animation is a
    // permutation of exactly these pixels, so one palette is exact.
    std::vector<uint32_t> unique(src.px);
    std::sort(unique.begin(), unique.end());
    unique.erase(std::unique(unique.begin(), unique.end()), unique.end());
    plan.palette = buildPalette(unique, 256);

    std::unordered_map<uint32_t, uint8_t> colorToIndex;
    colorToIndex.reserve(unique.size() * 2);
    for (uint32_t c : unique)
        colorToIndex.emplace(c, (uint8_t)nearestPaletteEntry(plan.palette, c));

    plan.w = w;
    plan.h = h;
    plan.n = n;
    plan.sourceIdx.resize(n);
    for (size_t i = 0; i < n; ++i)
        plan.sourceIdx[i] = colorToIndex[src.px[i]];

    // Rank pixels of both pictures by brightness.
    std::vector<int> srcOrder(n), dstOrder(n);
    for (size_t i = 0; i < n; ++i)
        srcOrder[i] = dstOrder[i] = (int)i;

    std::vector<double> srcLuma(n), dstLuma(n);
    for (size_t i = 0; i < n; ++i) {
        srcLuma[i] = luma(src.px[i]);
        dstLuma[i] = luma(dst.px[i]);
    }
    std::stable_sort(srcOrder.begin(), srcOrder.end(),
                     [&](int a, int b) { return srcLuma[a] < srcLuma[b]; });
    std::stable_sort(dstOrder.begin(), dstOrder.end(),
                     [&](int a, int b) { return dstLuma[a] < dstLuma[b]; });

    plan.palSorted.resize(n);
    plan.startPix.resize(n);
    plan.endPix.resize(n);
    plan.finalIdx.assign(n, 0);
    for (size_t k = 0; k < n; ++k) {
        plan.startPix[k] = srcOrder[k];
        plan.endPix[k] = dstOrder[k];
        plan.palSorted[k] = plan.sourceIdx[srcOrder[k]];
        // The still "marxized" picture: rank k lands on the pixel of rank k in
        // the target's brightness order.
        plan.finalIdx[dstOrder[k]] = plan.palSorted[k];
    }
    return true;
}

// One step of the animation: a still end picture or a morph interpolation.
enum FrameKind { FRAME_START = 0, FRAME_MORPH, FRAME_END };

struct SeqFrame {
    int kind = FRAME_START;
    double alpha = 0.0;
};

// The full sequence: hold frames of the source picture, the morph, hold
// frames of the rearranged picture, and - for seamless looping - the morph
// played backwards without repeating either end picture.
inline std::vector<SeqFrame> buildSchedule(int morphFrames, int holdFrames, bool pingPong)
{
    if (morphFrames < 1)
        morphFrames = 1;
    if (holdFrames < 0)
        holdFrames = 0;

    std::vector<SeqFrame> schedule;
    schedule.reserve((size_t)(2 * holdFrames + morphFrames + 1 + (pingPong ? morphFrames - 1 : 0)));
    for (int i = 0; i < holdFrames; ++i)
        schedule.push_back(SeqFrame{FRAME_START, 0.0});
    for (int t = 0; t <= morphFrames; ++t)
        schedule.push_back(SeqFrame{FRAME_MORPH, (double)t / (double)morphFrames});
    for (int i = 0; i < holdFrames; ++i)
        schedule.push_back(SeqFrame{FRAME_END, 1.0});
    if (pingPong)
        for (int t = morphFrames - 1; t >= 1; --t)
            schedule.push_back(SeqFrame{FRAME_MORPH, (double)t / (double)morphFrames});
    return schedule;
}

inline int totalFrames(int morphFrames, int holdFrames, bool pingPong)
{
    return (int)buildSchedule(morphFrames, holdFrames, pingPong).size();
}

// Fills pixels that no source pixel landed on (rounding collisions) from a
// neighbor, so intermediate frames have no black speckles.
inline void fillHoles(std::vector<uint8_t>& frame, std::vector<uint8_t>& written, int w, int h)
{
    for (int pass = 0; pass < 2; ++pass) {
        size_t filled = 0;
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                size_t i = (size_t)y * w + x;
                if (written[i])
                    continue;
                if (x > 0 && written[i - 1]) {
                    frame[i] = frame[i - 1];
                } else if (y > 0 && written[i - w]) {
                    frame[i] = frame[i - w];
                } else if (x + 1 < w && written[i + 1]) {
                    frame[i] = frame[i + 1];
                } else if (y + 1 < h && written[i + w]) {
                    frame[i] = frame[i + w];
                } else {
                    continue;
                }
                written[i] = 1;
                ++filled;
            }
        }
        if (filled == 0)
            break;
    }
}

// Renders one still morph frame (alpha 0 = source, 1 = rearranged picture).
inline void renderMorphFrame(const MorphPlan& plan, double alpha, std::vector<uint8_t>& out)
{
    const size_t n = plan.n;
    const int w = plan.w, h = plan.h;
    out.assign(n, 0);
    std::vector<uint8_t> written(n, 0);

    for (size_t k = 0; k < n; ++k) {
        int sx = plan.startPix[k] % w, sy = plan.startPix[k] / w;
        int ex = plan.endPix[k] % w, ey = plan.endPix[k] / w;
        int x = (int)std::lround(sx * (1.0 - alpha) + ex * alpha);
        int y = (int)std::lround(sy * (1.0 - alpha) + ey * alpha);
        if (x < 0) x = 0;
        if (x > w - 1) x = w - 1;
        if (y < 0) y = 0;
        if (y > h - 1) y = h - 1;
        size_t idx = (size_t)y * w + x;
        out[idx] = plan.palSorted[k];
        written[idx] = 1;
    }
    fillHoles(out, written, w, h);
}

// Palette indices -> 0x00RRGGBB pixels.
inline void toColors(const MorphPlan& plan, const std::vector<uint8_t>& idx, std::vector<uint32_t>& colors)
{
    colors.resize(idx.size());
    for (size_t i = 0; i < idx.size(); ++i) {
        const Rgb& c = plan.palette[idx[i]];
        colors[i] = ((uint32_t)c.r << 16) | ((uint32_t)c.g << 8) | c.b;
    }
}

// Renders one frame of the animation sequence.
inline void renderSequenceFrame(const MorphPlan& plan, int morphFrames, int holdFrames,
                                bool pingPong, int index, std::vector<uint8_t>& out)
{
    std::vector<SeqFrame> schedule = buildSchedule(morphFrames, holdFrames, pingPong);
    if (index < 0)
        index = 0;
    if (index >= (int)schedule.size())
        index = (int)schedule.size() - 1;

    const SeqFrame& step = schedule[(size_t)index];
    if (step.kind == FRAME_START)
        out = plan.sourceIdx;
    else if (step.kind == FRAME_END)
        out = plan.finalIdx;
    else
        renderMorphFrame(plan, step.alpha, out);
}

// Writes the whole animation: <hold> frames of the untouched source picture,
// the morph, then <hold> frames of the final rearranged picture, optionally
// followed by the morph in reverse for a seamless loop.
inline bool saveGifAnimation(const MorphPlan& plan, const std::wstring& path, int morphFrames,
                             int holdFrames, double fps, bool pingPong)
{
    if (!plan.ok())
        return false;
    if (fps < 0.2)
        fps = 0.2;

    const int delayCs = std::max(1, (int)std::lround(100.0 / fps));
    std::vector<SeqFrame> schedule = buildSchedule(morphFrames, holdFrames, pingPong);
    std::vector<GifFrame> frames;
    frames.reserve(schedule.size());

    std::vector<uint8_t> indices;
    for (size_t i = 0; i < schedule.size(); ++i) {
        renderSequenceFrame(plan, morphFrames, holdFrames, pingPong, (int)i, indices);
        GifFrame frame;
        frame.indices = indices;
        frame.delayCs = delayCs;
        frames.push_back(std::move(frame));
    }
    return writeGif(path, plan.w, plan.h, plan.palette, frames, 0);
}

// ---------------------------------------------------------------------------
// PNG export (GDI+)
// ---------------------------------------------------------------------------

inline int findEncoderClsid(const WCHAR* mimeType, CLSID* clsid)
{
    UINT num = 0, size = 0;
    if (Gdiplus::GetImageEncodersSize(&num, &size) != Gdiplus::Ok || size == 0)
        return -1;
    std::vector<uint8_t> buffer(size);
    Gdiplus::ImageCodecInfo* codecs = (Gdiplus::ImageCodecInfo*)buffer.data();
    if (Gdiplus::GetImageEncoders(num, size, codecs) != Gdiplus::Ok)
        return -1;
    for (UINT i = 0; i < num; ++i) {
        if (wcscmp(codecs[i].MimeType, mimeType) == 0) {
            *clsid = codecs[i].Clsid;
            return (int)i;
        }
    }
    return -1;
}

inline bool savePngColors(const std::wstring& path, int w, int h, const std::vector<uint32_t>& colors)
{
    if (w <= 0 || h <= 0 || colors.size() != (size_t)w * h)
        return false;

    CLSID clsid;
    if (findEncoderClsid(L"image/png", &clsid) < 0)
        return false;

    std::vector<uint8_t> bgra((size_t)w * h * 4);
    for (size_t i = 0; i < colors.size(); ++i) {
        bgra[i * 4 + 0] = (uint8_t)(colors[i] & 0xFF);          // B
        bgra[i * 4 + 1] = (uint8_t)((colors[i] >> 8) & 0xFF);   // G
        bgra[i * 4 + 2] = (uint8_t)((colors[i] >> 16) & 0xFF);  // R
        bgra[i * 4 + 3] = 255;                                  // A
    }

    Gdiplus::Bitmap bmp(w, h, PixelFormat32bppARGB);
    Gdiplus::Rect rect(0, 0, w, h);
    Gdiplus::BitmapData data;
    if (bmp.LockBits(&rect, Gdiplus::ImageLockModeWrite, PixelFormat32bppARGB, &data) != Gdiplus::Ok)
        return false;
    for (int y = 0; y < h; ++y)
        memcpy((uint8_t*)data.Scan0 + (size_t)y * data.Stride, bgra.data() + (size_t)y * w * 4,
               (size_t)w * 4);
    bmp.UnlockBits(&data);

    return bmp.Save(path.c_str(), &clsid, nullptr) == Gdiplus::Ok;
}

}  // namespace marxify
