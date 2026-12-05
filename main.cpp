// Marxify - Win32 GUI client for the picture rearranger / image morpher.
//
// Left: source and target picture. Middle: animation preview with playback.
// Right: animation settings and export. The GIF holds the untouched source
// picture, morphs, holds the rearranged picture and (optionally) plays the
// morph backwards for a seamless loop.
//
// Usage:
//   Marxify.exe                      start the GUI
//   Marxify.exe --src a.jpg --dst b.jpg --out morph.gif
//                                  render headless (used for verification)
//            [--frames 30] [--hold 8] [--fps 12] [--pingpong] [--frame N]
//
// Build: see build.sh (needs g++ and windres, nothing else).

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif

#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <commdlg.h>
#include <gdiplus.h>
#include <shellapi.h>

#include <cmath>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

#include "morph.h"

using namespace marxify;

namespace {

// --- Resource ids ----------------------------------------------------------
enum { RES_FONT_REGULAR = 101, RES_FONT_MEDIUM = 102, RES_FONT_SEMIBOLD = 103 };

// --- Control ids -----------------------------------------------------------
enum {
    IDC_LOAD_SRC = 1001,
    IDC_LOAD_TGT,
    IDC_SAVE_GIF,
    IDC_SAVE_PNG,
    IDC_PLAY,
    IDC_PINGPONG,
    IDC_EDIT_FRAMES = 1010,
    IDC_EDIT_HOLD,
    IDC_EDIT_FPS,
    IDC_SLIDER = 1020,
};

// --- Messages used by the custom slider ------------------------------------
const UINT WM_SLIDER_CHANGED = WM_APP + 10;
const UINT WM_SLIDER_SETPOS = WM_APP + 11;
const UINT WM_SLIDER_SETRANGE = WM_APP + 12;

// --- Layout ----------------------------------------------------------------
const int CLIENT_W = 1180;
const int CLIENT_H = 800;
const int LEFT_X = 32, LEFT_W = 250;
const int MID_X = 314, MID_W = 540;
const int RIGHT_X = 878, RIGHT_W = 270;
const int THUMB = 250;
const int PREVIEW_X = 314, PREVIEW_Y = 96, PREVIEW_W = 540, PREVIEW_H = 540;
const int ROW_Y[3] = {116, 160, 204};
const int FIELD_W = 90;

// --- Palette ---------------------------------------------------------------
const COLORREF COL_BG = RGB(6, 6, 6);
const COLORREF COL_CARD = RGB(13, 13, 14);
const COLORREF COL_CARD_EDGE = RGB(31, 31, 33);
const COLORREF COL_FIELD = RGB(20, 20, 21);
const COLORREF COL_FIELD_EDGE = RGB(40, 40, 42);
const COLORREF COL_TEXT = RGB(237, 237, 237);
const COLORREF COL_MUTED = RGB(122, 122, 126);
const COLORREF COL_DIM = RGB(74, 74, 78);
const COLORREF COL_RAIL = RGB(38, 38, 40);
const COLORREF COL_PRIMARY = RGB(238, 238, 238);

HINSTANCE g_inst = nullptr;
HWND g_hwnd = nullptr;

HFONT g_fontTitle = nullptr;
HFONT g_fontUI = nullptr;
HFONT g_fontMedium = nullptr;
HFONT g_fontSemi = nullptr;
HFONT g_fontLabel = nullptr;
HFONT g_fontSmall = nullptr;
const wchar_t* g_face = L"Segoe UI";

struct App {
    Raster src;
    Raster dstRaw;
    Raster dstFit;
    std::wstring srcPath, dstPath;

    MorphPlan plan;

    int morphFrames = 30;
    int holdFrames = 8;
    double fps = 12.0;
    bool pingPong = false;
    bool playing = false;

    int previewIndex = 0;
    std::vector<uint8_t> previewIdx;
    std::vector<uint32_t> previewColors;
    bool previewDirty = true;

    std::wstring status = L"Load a source and a target picture to begin.";
};

App g_app;

struct Cue {
    bool primary = false;
    bool isToggle = false;
    bool hover = false;
};

std::map<HWND, Cue> g_cues;
std::map<HWND, WNDPROC> g_oldProcs;

struct SliderState {
    int minValue = 0;
    int maxValue = 1;
    int value = 0;
    bool dragging = false;
};

SliderState g_slider;

// ---------------------------------------------------------------------------
// Fonts
// ---------------------------------------------------------------------------

bool loadEmbeddedFont(int resourceId)
{
    HRSRC info = FindResourceW(g_inst, MAKEINTRESOURCEW(resourceId), RT_RCDATA);
    if (!info)
        return false;
    HGLOBAL handle = LoadResource(g_inst, info);
    if (!handle)
        return false;
    void* data = LockResource(handle);
    DWORD size = SizeofResource(g_inst, info);
    if (!data || size == 0)
        return false;
    DWORD count = 0;
    HANDLE font = AddFontMemResourceEx(data, size, nullptr, &count);
    return font != nullptr && count > 0;
}

HFONT makeFont(int pixelHeight, int weight)
{
    return CreateFontW(-pixelHeight, 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                       CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, g_face);
}

void createFonts()
{
    if (loadEmbeddedFont(RES_FONT_REGULAR) && loadEmbeddedFont(RES_FONT_MEDIUM) &&
        loadEmbeddedFont(RES_FONT_SEMIBOLD))
        g_face = L"Geist";

    g_fontTitle = makeFont(31, FW_SEMIBOLD);
    g_fontUI = makeFont(14, FW_NORMAL);
    g_fontMedium = makeFont(14, FW_MEDIUM);
    g_fontSemi = makeFont(14, FW_SEMIBOLD);
    g_fontLabel = makeFont(11, FW_MEDIUM);
    g_fontSmall = makeFont(12, FW_NORMAL);
}

// ---------------------------------------------------------------------------
// Geometry helpers
// ---------------------------------------------------------------------------

RECT previewCard()
{
    return RECT{PREVIEW_X, PREVIEW_Y, PREVIEW_X + PREVIEW_W, PREVIEW_Y + PREVIEW_H};
}

RECT previewImage()
{
    RECT card = previewCard();
    RECT r{card.left + 14, card.top + 14, card.right - 14, card.bottom - 14};
    if (g_app.src.ok()) {
        int boxW = r.right - r.left, boxH = r.bottom - r.top;
        double scale = std::min((double)boxW / g_app.src.w, (double)boxH / g_app.src.h);
        int w = (int)std::lround(g_app.src.w * scale);
        int h = (int)std::lround(g_app.src.h * scale);
        RECT fitted{r.left + (boxW - w) / 2, r.top + (boxH - h) / 2, 0, 0};
        fitted.right = fitted.left + w;
        fitted.bottom = fitted.top + h;
        return fitted;
    }
    return r;
}

RECT fieldRect(int y)
{
    RECT r{RIGHT_X + RIGHT_W - FIELD_W, y - 8, RIGHT_X + RIGHT_W, y + 26};
    return r;
}


// ---------------------------------------------------------------------------
// Drawing primitives
// ---------------------------------------------------------------------------

void fillRect(HDC dc, RECT r, COLORREF color)
{
    HBRUSH brush = CreateSolidBrush(color);
    FillRect(dc, &r, brush);
    DeleteObject(brush);
}

void roundRect(HDC dc, RECT r, int radius, COLORREF fill, COLORREF edge, int edgeWidth = 1)
{
    HBRUSH brush = CreateSolidBrush(fill);
    HPEN pen = CreatePen(PS_SOLID, edgeWidth, edge);
    HGDIOBJ oldBrush = SelectObject(dc, brush);
    HGDIOBJ oldPen = SelectObject(dc, pen);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, radius, radius);
    SelectObject(dc, oldBrush);
    SelectObject(dc, oldPen);
    DeleteObject(brush);
    DeleteObject(pen);
}

void drawTextAt(HDC dc, const std::wstring& value, int x, int y, HFONT font, COLORREF color)
{
    HGDIOBJ old = SelectObject(dc, font);
    SetTextColor(dc, color);
    SetBkMode(dc, TRANSPARENT);
    TextOutW(dc, x, y, value.c_str(), (int)value.size());
    SelectObject(dc, old);
}

void drawTextIn(HDC dc, const std::wstring& value, RECT box, HFONT font, COLORREF color, UINT flags)
{
    HGDIOBJ old = SelectObject(dc, font);
    SetTextColor(dc, color);
    SetBkMode(dc, TRANSPARENT);
    DrawTextW(dc, value.c_str(), (int)value.size(), &box, flags);
    SelectObject(dc, old);
}

void drawDib(HDC dc, const std::vector<uint32_t>& px, int w, int h, RECT target)
{
    if (px.empty() || w <= 0 || h <= 0)
        return;
    BITMAPINFO bmi = {};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    SetStretchBltMode(dc, HALFTONE);
    SetBrushOrgEx(dc, 0, 0, nullptr);
    StretchDIBits(dc, target.left, target.top, target.right - target.left,
                  target.bottom - target.top, 0, 0, w, h, px.data(), &bmi, DIB_RGB_COLORS, SRCCOPY);
}

// ---------------------------------------------------------------------------
// State
// ---------------------------------------------------------------------------

int frameCount()
{
    return totalFrames(g_app.morphFrames, g_app.holdFrames, g_app.pingPong);
}

void setStatus(const std::wstring& value)
{
    g_app.status = value;
    if (g_hwnd) {
        RECT bar{0, CLIENT_H - 44, CLIENT_W, CLIENT_H};
        InvalidateRect(g_hwnd, &bar, FALSE);
        UpdateWindow(g_hwnd);
    }
}

std::wstring frameLabel()
{
    const int total = frameCount();
    std::vector<SeqFrame> schedule = buildSchedule(g_app.morphFrames, g_app.holdFrames, g_app.pingPong);
    int index = std::max(0, std::min(g_app.previewIndex, (int)schedule.size() - 1));
    const SeqFrame& step = schedule[(size_t)index];

    std::wstring phase = L"hold";
    if (step.kind == FRAME_MORPH)
        phase = step.alpha < 0.999 && index > g_app.holdFrames + g_app.morphFrames ? L"morph back"
                                                                                  : L"morph";
    else if (step.kind == FRAME_END)
        phase = L"hold";

    wchar_t buf[128];
    swprintf(buf, 128, L"Frame %d / %d  ·  %s  ·  %.0f fps", index + 1, total, phase.c_str(),
             g_app.fps);
    return buf;
}

void clampPreview()
{
    const int total = frameCount();
    if (g_app.previewIndex > total - 1)
        g_app.previewIndex = total - 1;
    if (g_app.previewIndex < 0)
        g_app.previewIndex = 0;
}

void updatePreviewFrame()
{
    if (!g_app.plan.ok()) {
        g_app.previewIdx.clear();
        g_app.previewColors.clear();
        g_app.previewDirty = false;
        return;
    }
    clampPreview();
    renderSequenceFrame(g_app.plan, g_app.morphFrames, g_app.holdFrames, g_app.pingPong,
                        g_app.previewIndex, g_app.previewIdx);
    toColors(g_app.plan, g_app.previewIdx, g_app.previewColors);
    g_app.previewDirty = false;
}

void syncSlider()
{
    HWND slider = GetDlgItem(g_hwnd, IDC_SLIDER);
    if (!slider)
        return;
    SendMessageW(slider, WM_SLIDER_SETRANGE, 0, MAKELPARAM(0, frameCount() - 1));
    SendMessageW(slider, WM_SLIDER_SETPOS, g_app.previewIndex, 0);
}

void invalidatePreview()
{
    RECT card = previewCard();
    InflateRect(&card, 6, 6);
    InvalidateRect(g_hwnd, &card, FALSE);
    RECT label{MID_X, 696, MID_X + MID_W, 726};
    InvalidateRect(g_hwnd, &label, FALSE);
}

void refreshPreview()
{
    g_app.previewDirty = true;
    updatePreviewFrame();
    syncSlider();
    invalidatePreview();
}

int timerInterval()
{
    double fps = g_app.fps > 0.2 ? g_app.fps : 0.2;
    return std::max(15, (int)std::lround(1000.0 / fps));
}

void stopPlayback()
{
    if (!g_app.playing)
        return;
    g_app.playing = false;
    KillTimer(g_hwnd, 1);
    SetDlgItemTextW(g_hwnd, IDC_PLAY, L"Play");
    InvalidateRect(GetDlgItem(g_hwnd, IDC_PLAY), nullptr, TRUE);
}

void startPlayback()
{
    if (!g_app.plan.ok()) {
        setStatus(L"Load a source and a target picture first.");
        return;
    }
    if (g_app.playing)
        return;
    g_app.playing = true;
    SetTimer(g_hwnd, 1, timerInterval(), nullptr);
    SetDlgItemTextW(g_hwnd, IDC_PLAY, L"Pause");
    InvalidateRect(GetDlgItem(g_hwnd, IDC_PLAY), nullptr, TRUE);
}

void togglePlayback()
{
    if (g_app.playing)
        stopPlayback();
    else
        startPlayback();
}

bool rebuildPlan()
{
    g_app.plan = MorphPlan();
    if (!g_app.src.ok() || !g_app.dstFit.ok()) {
        g_app.previewDirty = true;
        refreshPreview();
        return false;
    }
    if (!buildPlan(g_app.src, g_app.dstFit, g_app.plan)) {
        setStatus(L"Could not analyse the pictures.");
        return false;
    }
    refreshPreview();
    InvalidateRect(g_hwnd, nullptr, FALSE);
    return true;
}

void loadSource(const std::wstring& path)
{
    Raster loaded = loadRaster(path, 0, 0);
    if (!loaded.ok()) {
        MessageBoxW(g_hwnd, L"That picture could not be opened.", L"Marxify", MB_ICONERROR | MB_OK);
        return;
    }
    g_app.src = std::move(loaded);
    g_app.srcPath = path;
    if (g_app.dstRaw.ok())
        g_app.dstFit = loadRaster(g_app.dstPath, g_app.src.w, g_app.src.h);
    else
        g_app.dstFit = Raster();

    wchar_t buf[160];
    swprintf(buf, 160, L"Source loaded  ·  %d x %d", g_app.src.w, g_app.src.h);
    setStatus(buf);
    rebuildPlan();
}

void loadTarget(const std::wstring& path)
{
    Raster raw = loadRaster(path, 0, 0);
    if (!raw.ok()) {
        MessageBoxW(g_hwnd, L"That picture could not be opened.", L"Marxify", MB_ICONERROR | MB_OK);
        return;
    }
    g_app.dstRaw = std::move(raw);
    g_app.dstPath = path;
    g_app.dstFit = g_app.src.ok() ? loadRaster(path, g_app.src.w, g_app.src.h) : g_app.dstRaw;

    wchar_t buf[160];
    swprintf(buf, 160, L"Target loaded  ·  %d x %d", g_app.dstRaw.w, g_app.dstRaw.h);
    setStatus(buf);
    rebuildPlan();
}

// ---------------------------------------------------------------------------
// Dialogs
// ---------------------------------------------------------------------------

std::wstring pickPicture()
{
    wchar_t file[1024] = L"";
    OPENFILENAMEW ofn = {};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_hwnd;
    ofn.lpstrFilter = L"Pictures\0*.jpg;*.jpeg;*.png;*.bmp;*.gif;*.tif;*.tiff\0All files\0*.*\0";
    ofn.lpstrFile = file;
    ofn.nMaxFile = 1024;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    return GetOpenFileNameW(&ofn) ? std::wstring(file) : std::wstring();
}

std::wstring pickSave(const wchar_t* filter, const wchar_t* defExt, const wchar_t* name)
{
    wchar_t file[1024] = L"";
    wcsncpy(file, name, 1023);
    OPENFILENAMEW ofn = {};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_hwnd;
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = file;
    ofn.nMaxFile = 1024;
    ofn.lpstrDefExt = defExt;
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    return GetSaveFileNameW(&ofn) ? std::wstring(file) : std::wstring();
}

void doSaveGif()
{
    if (!g_app.plan.ok()) {
        MessageBoxW(g_hwnd, L"Load a source and a target picture first.", L"Marxify",
                    MB_ICONINFORMATION | MB_OK);
        return;
    }
    std::wstring path = pickSave(L"Animated GIF\0*.gif\0", L"gif", L"marxify.gif");
    if (path.empty())
        return;

    stopPlayback();
    HCURSOR previous = SetCursor(LoadCursorW(nullptr, IDC_WAIT));
    const int total = frameCount();
    wchar_t buf[240];
    swprintf(buf, 240, L"Rendering %d frames  ·  %d hold, %d morph%s, %d hold...", total,
             g_app.holdFrames, g_app.morphFrames + 1, g_app.pingPong ? L" + reverse" : L"",
             g_app.holdFrames);
    setStatus(buf);

    bool ok = saveGifAnimation(g_app.plan, path, g_app.morphFrames, g_app.holdFrames, g_app.fps,
                               g_app.pingPong);
    if (ok) {
        swprintf(buf, 240, L"Saved %d frames  ·  %s", total, path.c_str());
        setStatus(buf);
    } else {
        setStatus(L"Saving the GIF failed.");
        MessageBoxW(g_hwnd, L"The GIF could not be written. Try another folder.", L"Marxify",
                    MB_ICONERROR | MB_OK);
    }
    SetCursor(previous);
}

void doSavePng()
{
    if (!g_app.plan.ok()) {
        MessageBoxW(g_hwnd, L"Load a source and a target picture first.", L"Marxify",
                    MB_ICONINFORMATION | MB_OK);
        return;
    }
    std::wstring path = pickSave(L"PNG picture\0*.png\0", L"png", L"marxify.png");
    if (path.empty())
        return;
    updatePreviewFrame();
    if (savePngColors(path, g_app.plan.w, g_app.plan.h, g_app.previewColors))
        setStatus(std::wstring(L"Saved still frame  ·  ") + path);
    else {
        setStatus(L"Saving the PNG failed.");
        MessageBoxW(g_hwnd, L"The PNG could not be written.", L"Marxify", MB_ICONERROR | MB_OK);
    }
}

// ---------------------------------------------------------------------------
// Painting
// ---------------------------------------------------------------------------

void paintButton(const DRAWITEMSTRUCT* item)
{
    auto it = g_cues.find(item->hwndItem);
    const Cue cue = it != g_cues.end() ? it->second : Cue();
    const bool pressed = (item->itemState & ODS_SELECTED) != 0;
    const bool active = cue.primary || (cue.isToggle && g_app.pingPong);

    RECT r = item->rcItem;
    COLORREF fill = COL_CARD;
    COLORREF edge = COL_CARD_EDGE;
    COLORREF textColor = COL_TEXT;

    if (active) {
        fill = pressed ? RGB(200, 200, 200) : (cue.hover ? RGB(255, 255, 255) : COL_PRIMARY);
        edge = fill;
        textColor = RGB(8, 8, 8);
    } else {
        fill = pressed ? RGB(30, 30, 32) : (cue.hover ? RGB(27, 27, 29) : COL_CARD);
        edge = cue.hover ? RGB(58, 58, 60) : COL_CARD_EDGE;
        textColor = COL_TEXT;
    }

    HDC dc = item->hDC;
    roundRect(dc, r, 10, fill, edge);

    std::wstring caption = cue.isToggle ? L"Ping-pong loop" : L"";
    if (!cue.isToggle) {
        wchar_t buf[64] = L"";
        GetWindowTextW(item->hwndItem, buf, 63);
        caption = buf;
    }

    if (cue.isToggle) {
        // Switch on the right, label on the left.
        RECT label = r;
        label.left += 16;
        drawTextIn(dc, caption, label, g_fontMedium, textColor, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

        const int pillW = 38, pillH = 20;
        RECT pill{r.right - 16 - pillW, (r.top + r.bottom) / 2 - pillH / 2, 0, 0};
        pill.right = pill.left + pillW;
        pill.bottom = pill.top + pillH;
        if (active) {
            roundRect(dc, pill, pillH, RGB(60, 60, 62), RGB(60, 60, 62));
            const int knob = pillH - 6;
            RECT dot{pill.right - 3 - knob, pill.top + 3, 0, 0};
            dot.right = dot.left + knob;
            dot.bottom = dot.top + knob;
            roundRect(dc, dot, knob, COL_PRIMARY, COL_PRIMARY);
        } else {
            roundRect(dc, pill, pillH, RGB(26, 26, 28), RGB(56, 56, 58));
            const int knob = pillH - 6;
            RECT dot{pill.left + 3, pill.top + 3, 0, 0};
            dot.right = dot.left + knob;
            dot.bottom = dot.top + knob;
            roundRect(dc, dot, knob, RGB(130, 130, 134), RGB(130, 130, 134));
        }
    } else {
        RECT label = r;
        drawTextIn(dc, caption, label, g_fontMedium, textColor, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }


}

void paintThumb(HDC dc, int y, const wchar_t* caption, const Raster& raster)
{
    drawTextAt(dc, caption, LEFT_X, y, g_fontLabel, COL_MUTED);

    RECT card{LEFT_X, y + 20, LEFT_X + THUMB, y + 20 + THUMB};
    roundRect(dc, card, 12, COL_CARD, COL_CARD_EDGE);
    if (raster.ok()) {
        RECT inner{card.left + 1, card.top + 1, card.right - 1, card.bottom - 1};
        drawDib(dc, raster.px, raster.w, raster.h, inner);
    } else {
        drawTextIn(dc, L"Drop a picture here", card, g_fontUI, COL_DIM,
                   DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
}

void paint()
{
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(g_hwnd, &ps);

    RECT full{0, 0, CLIENT_W, CLIENT_H};
    fillRect(dc, full, COL_BG);

    drawTextAt(dc, L"Marxify", LEFT_X, 20, g_fontTitle, COL_TEXT);

    // Left column ---------------------------------------------------------
    paintThumb(dc, 76, L"SOURCE", g_app.src);
    paintThumb(dc, 424, L"TARGET", g_app.dstRaw);

    // Middle column -------------------------------------------------------
    drawTextAt(dc, L"PREVIEW", MID_X, 76, g_fontLabel, COL_MUTED);
    RECT card = previewCard();
    roundRect(dc, card, 14, COL_CARD, COL_CARD_EDGE);
    if (!g_app.previewColors.empty()) {
        RECT image = previewImage();
        drawDib(dc, g_app.previewColors, g_app.plan.w, g_app.plan.h, image);
    } else {
        drawTextIn(dc, L"Load both pictures to see the morph.", card, g_fontUI, COL_DIM,
                   DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
    drawTextAt(dc, frameLabel(), MID_X + 2, 700, g_fontSmall, COL_MUTED);

    // Right column --------------------------------------------------------
    drawTextAt(dc, L"SETTINGS", RIGHT_X, 76, g_fontLabel, COL_MUTED);

    const wchar_t* labels[3] = {L"Morph frames", L"Hold frames", L"Frame rate (fps)"};
    for (int i = 0; i < 3; ++i) {
        drawTextAt(dc, labels[i], RIGHT_X, ROW_Y[i], g_fontUI, COL_TEXT);
        RECT field = fieldRect(ROW_Y[i]);
        roundRect(dc, field, 8, COL_FIELD, COL_FIELD_EDGE);
    }

    wchar_t totalBuf[96];
    swprintf(totalBuf, 96, L"%d frames total", frameCount());
    drawTextAt(dc, totalBuf, RIGHT_X, 304, g_fontSmall, COL_MUTED);

    drawTextAt(dc, L"Hold frames also pad the start and end of the loop.", RIGHT_X, 466,
               g_fontSmall, COL_DIM);

    // Status bar ----------------------------------------------------------
    RECT line{LEFT_X, CLIENT_H - 48, CLIENT_W - LEFT_X, CLIENT_H - 47};
    fillRect(dc, line, COL_CARD_EDGE);
    drawTextAt(dc, g_app.status, LEFT_X, CLIENT_H - 34, g_fontSmall, COL_MUTED);

    EndPaint(g_hwnd, &ps);
}

// ---------------------------------------------------------------------------
// Custom slider
// ---------------------------------------------------------------------------

LRESULT CALLBACK sliderProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT client;
        GetClientRect(hwnd, &client);
        fillRect(dc, client, COL_BG);

        const int railInset = 8;
        const int railLeft = railInset, railRight = client.right - railInset;
        const int centerY = (client.top + client.bottom) / 2;
        const int knob = 14;

        RECT rail{railLeft, centerY - 2, railRight, centerY + 2};
        roundRect(dc, rail, 4, COL_RAIL, COL_RAIL);

        const int span = std::max(1, g_slider.maxValue - g_slider.minValue);
        const double t = (double)(g_slider.value - g_slider.minValue) / span;
        const int knobX = railLeft + (int)std::lround(t * (railRight - railLeft));

        if (knobX > railLeft) {
            RECT filled{railLeft, rail.top, knobX, rail.bottom};
            roundRect(dc, filled, 4, RGB(90, 90, 94), RGB(90, 90, 94));
        }
        RECT dot{knobX - knob / 2, centerY - knob / 2, 0, 0};
        dot.right = dot.left + knob;
        dot.bottom = dot.top + knob;
        roundRect(dc, dot, knob, COL_PRIMARY, COL_PRIMARY);
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_LBUTTONDOWN: {
        g_slider.dragging = true;
        SetCapture(hwnd);
        SetFocus(hwnd);
        SendMessageW(hwnd, WM_MOUSEMOVE, 0, lp);
        return 0;
    }

    case WM_MOUSEMOVE: {
        if (!g_slider.dragging)
            return 0;
        RECT client;
        GetClientRect(hwnd, &client);
        const int railInset = 8;
        const int x = GET_X_LPARAM(lp);
        const int trackWidth = std::max(1, (int)(client.right - 2 * railInset));
        double t = (double)(x - railInset) / trackWidth;
        t = std::max(0.0, std::min(1.0, t));
        int value = g_slider.minValue +
                    (int)std::lround(t * (g_slider.maxValue - g_slider.minValue));
        if (value != g_slider.value) {
            g_slider.value = value;
            InvalidateRect(hwnd, nullptr, FALSE);
            PostMessageW(GetParent(hwnd), WM_SLIDER_CHANGED, (WPARAM)value, 0);
        }
        return 0;
    }

    case WM_LBUTTONUP:
        g_slider.dragging = false;
        ReleaseCapture();
        return 0;

    case WM_SLIDER_SETPOS:
        g_slider.value = (int)wp;
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;

    case WM_SLIDER_SETRANGE:
        g_slider.minValue = (int)LOWORD(lp);
        g_slider.maxValue = (int)HIWORD(lp);
        if (g_slider.maxValue <= g_slider.minValue)
            g_slider.maxValue = g_slider.minValue + 1;
        g_slider.value = std::max(g_slider.minValue, std::min(g_slider.value, g_slider.maxValue));
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;

    case WM_ERASEBKGND:
        return 1;

    case WM_SETCURSOR:
        SetCursor(LoadCursorW(nullptr, IDC_HAND));
        return TRUE;

    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

// ---------------------------------------------------------------------------
// Controls
// ---------------------------------------------------------------------------

LRESULT CALLBACK buttonSubclass(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_MOUSEMOVE:
        if (!g_cues[hwnd].hover) {
            g_cues[hwnd].hover = true;
            TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, hwnd, 0};
            TrackMouseEvent(&track);
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        break;
    case WM_MOUSELEAVE:
        g_cues[hwnd].hover = false;
        InvalidateRect(hwnd, nullptr, FALSE);
        break;
    default:
        break;
    }
    auto it = g_oldProcs.find(hwnd);
    return CallWindowProcW(it != g_oldProcs.end() ? it->second : DefWindowProcW, hwnd, msg, wp, lp);
}

HWND makeButton(HWND parent, int id, const wchar_t* caption, int x, int y, int w, int h,
                bool primary, bool isToggle)
{
    HWND button = CreateWindowW(L"BUTTON", caption, WS_CHILD | WS_VISIBLE | BS_OWNERDRAW, x, y, w, h,
                                parent, (HMENU)(INT_PTR)id, g_inst, nullptr);
    Cue cue;
    cue.primary = primary;
    cue.isToggle = isToggle;
    g_cues[button] = cue;
    g_oldProcs[button] =
        (WNDPROC)SetWindowLongPtrW(button, GWLP_WNDPROC, (LONG_PTR)buttonSubclass);
    return button;
}

HWND makeField(HWND parent, int id, int y, double value, bool integer)
{
    RECT field = fieldRect(y);
    wchar_t buf[32];
    if (integer)
        swprintf(buf, 32, L"%d", (int)std::lround(value));
    else if (std::fabs(value - std::round(value)) < 0.01)
        swprintf(buf, 32, L"%.0f", value);
    else
        swprintf(buf, 32, L"%.1f", value);

    return CreateWindowW(L"EDIT", buf,
                         WS_CHILD | WS_VISIBLE | ES_CENTER | ES_AUTOHSCROLL | (integer ? ES_NUMBER : 0),
                         field.left + 8, field.top + 6, field.right - field.left - 16, 24, parent,
                         (HMENU)(INT_PTR)id, g_inst, nullptr);
}

void createControls(HWND hwnd)
{
    makeButton(hwnd, IDC_LOAD_SRC, L"Import source", LEFT_X, 358, LEFT_W, 40, false, false);
    makeButton(hwnd, IDC_LOAD_TGT, L"Import target", LEFT_X, 706, LEFT_W, 40, false, false);

    SendMessageW(makeField(hwnd, IDC_EDIT_FRAMES, ROW_Y[0], g_app.morphFrames, true), WM_SETFONT,
                 (WPARAM)g_fontSemi, TRUE);
    SendMessageW(makeField(hwnd, IDC_EDIT_HOLD, ROW_Y[1], g_app.holdFrames, true), WM_SETFONT,
                 (WPARAM)g_fontSemi, TRUE);
    SendMessageW(makeField(hwnd, IDC_EDIT_FPS, ROW_Y[2], g_app.fps, false), WM_SETFONT,
                 (WPARAM)g_fontSemi, TRUE);

    makeButton(hwnd, IDC_PINGPONG, L"Ping-pong loop", RIGHT_X, 244, RIGHT_W, 44, false, true);
    makeButton(hwnd, IDC_PLAY, L"Play", MID_X, 650, 88, 42, false, false);

    HWND slider = CreateWindowW(L"MarxSlider", L"", WS_CHILD | WS_VISIBLE, MID_X + 100, 646,
                                MID_W - 100, 50, hwnd, (HMENU)(INT_PTR)IDC_SLIDER, g_inst,
                                nullptr);
    SendMessageW(slider, WM_SLIDER_SETRANGE, 0, MAKELPARAM(0, frameCount() - 1));
    SendMessageW(slider, WM_SLIDER_SETPOS, 0, 0);

    makeButton(hwnd, IDC_SAVE_GIF, L"Export animated GIF", RIGHT_X, 340, RIGHT_W, 46, true, false);
    makeButton(hwnd, IDC_SAVE_PNG, L"Export current frame (PNG)", RIGHT_X, 392, RIGHT_W, 46, false,
               false);
}

// ---------------------------------------------------------------------------
// Commands
// ---------------------------------------------------------------------------

int readFieldInt(int id, int fallback)
{
    wchar_t buf[32] = L"";
    GetDlgItemTextW(g_hwnd, id, buf, 31);
    wchar_t* end = nullptr;
    long value = wcstol(buf, &end, 10);
    if (end == buf)
        return fallback;
    return (int)value;
}

double readFieldDouble(int id, double fallback)
{
    wchar_t buf[32] = L"";
    GetDlgItemTextW(g_hwnd, id, buf, 31);
    wchar_t* end = nullptr;
    double value = wcstod(buf, &end);
    if (end == buf)
        return fallback;
    return value;
}

void onCommand(int id, int notification)
{
    switch (id) {
    case IDC_LOAD_SRC: {
        if (notification != BN_CLICKED)
            break;
        std::wstring path = pickPicture();
        if (!path.empty())
            loadSource(path);
        break;
    }
    case IDC_LOAD_TGT: {
        if (notification != BN_CLICKED)
            break;
        std::wstring path = pickPicture();
        if (!path.empty())
            loadTarget(path);
        break;
    }
    case IDC_SAVE_GIF:
        if (notification == BN_CLICKED)
            doSaveGif();
        break;
    case IDC_SAVE_PNG:
        if (notification == BN_CLICKED)
            doSavePng();
        break;
    case IDC_PLAY:
        if (notification == BN_CLICKED)
            togglePlayback();
        break;
    case IDC_PINGPONG:
        if (notification == BN_CLICKED) {
            g_app.pingPong = !g_app.pingPong;
            clampPreview();
            refreshPreview();
            InvalidateRect(GetDlgItem(g_hwnd, IDC_PINGPONG), nullptr, TRUE);
            setStatus(g_app.pingPong ? L"Ping-pong loop on  ·  the morph plays backwards."
                                     : L"Ping-pong loop off  ·  forward only.");
            InvalidateRect(g_hwnd, nullptr, FALSE);
        }
        break;
    case IDC_EDIT_FRAMES:
        if (notification == EN_CHANGE) {
            int value = readFieldInt(IDC_EDIT_FRAMES, g_app.morphFrames);
            g_app.morphFrames = std::max(1, std::min(600, value));
            clampPreview();
            updatePreviewFrame();
            syncSlider();
            invalidatePreview();
            RECT total{RIGHT_X, 296, RIGHT_X + RIGHT_W, 326};
            InvalidateRect(g_hwnd, &total, FALSE);
        }
        break;
    case IDC_EDIT_HOLD:
        if (notification == EN_CHANGE) {
            int value = readFieldInt(IDC_EDIT_HOLD, g_app.holdFrames);
            g_app.holdFrames = std::max(0, std::min(200, value));
            clampPreview();
            updatePreviewFrame();
            syncSlider();
            invalidatePreview();
            RECT total{RIGHT_X, 296, RIGHT_X + RIGHT_W, 326};
            InvalidateRect(g_hwnd, &total, FALSE);
        }
        break;
    case IDC_EDIT_FPS:
        if (notification == EN_CHANGE) {
            double value = readFieldDouble(IDC_EDIT_FPS, g_app.fps);
            g_app.fps = std::max(1.0, std::min(60.0, value));
            if (g_app.playing)
                SetTimer(g_hwnd, 1, timerInterval(), nullptr);
            RECT label{MID_X, 696, MID_X + MID_W, 726};
            InvalidateRect(g_hwnd, &label, FALSE);
        }
        break;
    default:
        break;
    }
}

LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CREATE:
        g_hwnd = hwnd;
        createControls(hwnd);
        DragAcceptFiles(hwnd, TRUE);
        return 0;

    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT:
        paint();
        return 0;

    case WM_DRAWITEM:
        paintButton((const DRAWITEMSTRUCT*)lp);
        return TRUE;

    case WM_CTLCOLOREDIT: {
        SetTextColor((HDC)wp, COL_TEXT);
        SetBkColor((HDC)wp, COL_FIELD);
        static HBRUSH fieldBrush = CreateSolidBrush(COL_FIELD);
        return (LRESULT)fieldBrush;
    }

    case WM_DROPFILES: {
        HDROP drop = (HDROP)wp;
        POINT point{0, 0};
        DragQueryPoint(drop, &point);
        wchar_t path[MAX_PATH] = L"";
        UINT got = DragQueryFileW(drop, 0, path, MAX_PATH);
        DragFinish(drop);
        if (got == 0)
            return 0;

        // Left column: upper half is the source, lower half the target.
        // Anywhere else the first empty slot is filled, then the target.
        bool toTarget = point.x < MID_X ? point.y > 400 : g_app.src.ok();
        if (toTarget)
            loadTarget(path);
        else
            loadSource(path);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }

    case WM_SLIDER_CHANGED:
        stopPlayback();
        g_app.previewIndex = (int)wp;
        updatePreviewFrame();
        invalidatePreview();
        return 0;

    case WM_TIMER:
        if (wp == 1 && g_app.playing) {
            const int total = frameCount();
            g_app.previewIndex = (g_app.previewIndex + 1) % std::max(1, total);
            updatePreviewFrame();
            SendMessageW(GetDlgItem(hwnd, IDC_SLIDER), WM_SLIDER_SETPOS, g_app.previewIndex, 0);
            invalidatePreview();
        }
        return 0;

    case WM_COMMAND:
        onCommand(LOWORD(wp), HIWORD(wp));
        return 0;

    case WM_DESTROY:
        KillTimer(hwnd, 1);
        PostQuitMessage(0);
        return 0;

    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

// ---------------------------------------------------------------------------
// CLI mode
// ---------------------------------------------------------------------------

void attachConsole()
{
    if (!AttachConsole(ATTACH_PARENT_PROCESS))
        return;
    FILE* dummy = nullptr;
    freopen_s(&dummy, "CONOUT$", "w", stdout);
    freopen_s(&dummy, "CONOUT$", "w", stderr);
}

int runCli(const std::vector<std::wstring>& args)
{
    attachConsole();

    std::wstring src, dst, outPath;
    int morphFrames = 30, holdFrames = 8, frameIndex = -1;
    double fps = 12.0;
    bool pingPong = false;

    for (size_t i = 0; i < args.size(); ++i) {
        const std::wstring& a = args[i];
        auto nextInt = [&](int& value) {
            if (i + 1 < args.size())
                value = _wtoi(args[++i].c_str());
        };
        auto nextDouble = [&](double& value) {
            if (i + 1 < args.size())
                value = _wtof(args[++i].c_str());
        };
        auto nextStr = [&](std::wstring& value) {
            if (i + 1 < args.size())
                value = args[++i];
        };

        if (a == L"--src")
            nextStr(src);
        else if (a == L"--dst")
            nextStr(dst);
        else if (a == L"--out")
            nextStr(outPath);
        else if (a == L"--frames")
            nextInt(morphFrames);
        else if (a == L"--hold")
            nextInt(holdFrames);
        else if (a == L"--fps")
            nextDouble(fps);
        else if (a == L"--delay") {
            int ms = 80;
            nextInt(ms);
            fps = ms > 0 ? 1000.0 / ms : 12.0;
        } else if (a == L"--pingpong" || a == L"--loop")
            pingPong = true;
        else if (a == L"--frame")
            nextInt(frameIndex);
        else if (a == L"--help" || a == L"-h") {
            wprintf(L"Marxify 1.1\n");
            wprintf(L"  --src <file>     source picture\n");
            wprintf(L"  --dst <file>     target picture\n");
            wprintf(L"  --out <file>     .gif animation or .png still\n");
            wprintf(L"  --frames <n>     morph frames (default 30)\n");
            wprintf(L"  --hold <n>       hold frames at start and end (default 8)\n");
            wprintf(L"  --fps <n>        frame rate (default 12)\n");
            wprintf(L"  --pingpong       play the morph backwards for a seamless loop\n");
            wprintf(L"  --frame <n>      sequence index to export as .png\n");
            return 0;
        }
    }

    if (src.empty() || dst.empty() || outPath.empty()) {
        fwprintf(stderr, L"Marxify CLI: --src, --dst and --out are required.\n");
        return 2;
    }

    Raster s = loadRaster(src, 0, 0);
    if (!s.ok()) {
        fwprintf(stderr, L"Marxify CLI: cannot read source picture.\n");
        return 3;
    }
    Raster d = loadRaster(dst, s.w, s.h);
    if (!d.ok()) {
        fwprintf(stderr, L"Marxify CLI: cannot read target picture.\n");
        return 3;
    }

    MorphPlan plan;
    if (!buildPlan(s, d, plan)) {
        fwprintf(stderr, L"Marxify CLI: could not build the morph.\n");
        return 4;
    }

    if (outPath.size() > 4 &&
        (_wcsicmp(outPath.c_str() + outPath.size() - 4, L".png") == 0)) {
        int idx = frameIndex < 0 ? totalFrames(morphFrames, holdFrames, pingPong) - 1 : frameIndex;
        std::vector<uint8_t> indices;
        std::vector<uint32_t> colors;
        renderSequenceFrame(plan, morphFrames, holdFrames, pingPong, idx, indices);
        toColors(plan, indices, colors);
        if (!savePngColors(outPath, plan.w, plan.h, colors)) {
            fwprintf(stderr, L"Marxify CLI: could not write PNG.\n");
            return 5;
        }
        wprintf(L"Wrote %s (%dx%d, frame %d)\n", outPath.c_str(), plan.w, plan.h, idx);
        return 0;
    }

    if (!saveGifAnimation(plan, outPath, morphFrames, holdFrames, fps, pingPong)) {
        fwprintf(stderr, L"Marxify CLI: could not write GIF.\n");
        return 5;
    }
    wprintf(L"Wrote %s (%dx%d, %d frames, %.0f fps%s, palette %zu colors)\n", outPath.c_str(),
            plan.w, plan.h, totalFrames(morphFrames, holdFrames, pingPong), fps,
            pingPong ? L", ping-pong" : L"", plan.palette.size());
    return 0;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, LPWSTR, int)
{
    g_inst = instance;
    SetProcessDPIAware();

    Gdiplus::GdiplusStartupInput gdiplusInput;
    ULONG_PTR gdiplusToken = 0;
    Gdiplus::GdiplusStartup(&gdiplusToken, &gdiplusInput, nullptr);

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::vector<std::wstring> args;
    for (int i = 1; i < argc; ++i)
        args.push_back(argv[i]);
    if (argv)
        LocalFree(argv);

    if (!args.empty()) {
        int code = runCli(args);
        Gdiplus::GdiplusShutdown(gdiplusToken);
        return code;
    }

    INITCOMMONCONTROLSEX icc = {sizeof(icc), ICC_BAR_CLASSES | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);

    createFonts();

    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = wndProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = L"MarxifyWindow";
    RegisterClassExW(&wc);

    WNDCLASSEXW sc = {};
    sc.cbSize = sizeof(sc);
    sc.style = CS_HREDRAW | CS_VREDRAW;
    sc.lpfnWndProc = sliderProc;
    sc.hInstance = instance;
    sc.hCursor = LoadCursorW(nullptr, IDC_HAND);
    sc.hbrBackground = nullptr;
    sc.lpszClassName = L"MarxSlider";
    RegisterClassExW(&sc);

    const DWORD style =
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN;
    RECT rect = {0, 0, CLIENT_W, CLIENT_H};
    AdjustWindowRect(&rect, style, FALSE);

    g_hwnd = CreateWindowExW(0, L"MarxifyWindow", L"Marxify", style, CW_USEDEFAULT, CW_USEDEFAULT,
                             rect.right - rect.left, rect.bottom - rect.top, nullptr, nullptr,
                             instance, nullptr);
    if (!g_hwnd) {
        Gdiplus::GdiplusShutdown(gdiplusToken);
        return 1;
    }

    ShowWindow(g_hwnd, SW_SHOW);
    UpdateWindow(g_hwnd);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    Gdiplus::GdiplusShutdown(gdiplusToken);
    return (int)msg.wParam;
}
