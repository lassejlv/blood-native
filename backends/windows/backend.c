#ifndef _WIN32
#error "blood-native's Windows backend only builds for Windows."
#endif
#define UNICODE
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define COBJMACROS
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <uxtheme.h>
#include <vsstyle.h>
#include <initguid.h>
#include <oleacc.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include "backend.h"

// A desktop app has no console window. Blood's entry point is still `main`.
#pragma comment(linker, "/subsystem:windows /entry:mainCRTStartup")

// Columns, rows and spacers are only layout. Every other control is a child of the window, or of
// the list it scrolls in.
typedef struct {
    uint32_t id, kind, parent;
    uint32_t *children;
    size_t count, capacity;
    HWND hwnd;
    WNDPROC proc;
    bool quiet, glass, reorder;
    uint32_t look, role, spacing, padding;
    int min_width, width, height; // what it asks for, in pixels
    RECT frame, shown;            // where it should be and where its window is
    int content, scroll, wheel;   // lists only
} Node;

// What bn_alert, bn_pick or bn_launch asked for.
typedef struct {
    uint32_t (*run)(void);   // does it and returns the answer; NULL once it's started
    uint32_t kind;           // alert style, or what to pick or launch
    wchar_t *text, *message; // an alert's title and message, a suggested name, or a target
    wchar_t **items;         // an alert's labels, or a picker's extensions
    size_t count, primary;
} Request;

enum { DISMISS = 1 }; // the window's timer

static struct {
    HWND window, last_focus;
    HANDLE styles;
    IAccPropServices *names;
    ULONG_PTR styles_cookie;
    Node **nodes;
    size_t capacity;
    uint32_t root;
    BNEvent *events;
    size_t first_event, event_count, event_capacity;
    UINT dpi;
    HFONT body, title;
    int line_height;
    bool visible, setting, needs_layout, reorder;
    bool dark, contrast, glass;
    COLORREF back, field, text, faint, red, border;
    uint32_t card;
    HBRUSH back_brush, field_brush, card_brush, matte_brush;
    bool matting, asking;
    Request request;
    char *answer;
    size_t answer_length;
} app;

static void *grow(void *items, size_t *capacity, size_t needed, size_t size) {
    if (needed <= *capacity) return items;
    size_t next = *capacity ? *capacity * 2 : 16;
    if (next < needed) next = needed;
    items = realloc(items, next * size);
    if (!items) abort();
    memset((char *)items + *capacity * size, 0, (next - *capacity) * size);
    *capacity = next;
    return items;
}

static Node *node(uint32_t id) { return id < app.capacity ? app.nodes[id] : NULL; }
static Node *node_of(HWND hwnd) { return hwnd && hwnd != app.window ? node((uint32_t)GetWindowLongPtrW(hwnd, GWLP_USERDATA)) : NULL; }
static bool is_stack(const Node *n) { return n->kind == BN_COLUMN || n->kind == BN_ROW; }
static bool background(void) { return GetEnvironmentVariableW(L"BLOOD_NATIVE_BACKGROUND", NULL, 0) != 0; }
static int px(int points) { return MulDiv(points, (int)app.dpi, 96); }
static int hairline(void) { return app.dpi < 192 ? 1 : (int)app.dpi / 96; }
static int smaller(int a, int b) { return a < b ? a : b; }
static int larger(int a, int b) { return a > b ? a : b; }

// Windows gives a & in a title to the next letter as its shortcut. Doubled, it's just an &.
static wchar_t *wide(const uint8_t *text, size_t length, bool title) {
    int size = length ? MultiByteToWideChar(CP_UTF8, 0, (const char *)text, (int)length, NULL, 0) : 0;
    wchar_t *raw = calloc((size_t)size + 1, sizeof *raw), *out = calloc((size_t)size * 2 + 1, sizeof *out);
    if (!raw || !out) abort();
    if (size) MultiByteToWideChar(CP_UTF8, 0, (const char *)text, (int)length, raw, size);
    for (int i = 0, at = 0; i < size; i++) {
        out[at++] = raw[i];
        if (title && raw[i] == L'&') out[at++] = L'&';
    }
    free(raw);
    return out;
}

static wchar_t *text_of(HWND hwnd) {
    int length = GetWindowTextLengthW(hwnd);
    wchar_t *text = calloc((size_t)length + 1, sizeof *text);
    if (!text) abort();
    GetWindowTextW(hwnd, text, length + 1);
    return text;
}

// The empty message wakes `bn_wait` when the report came from inside another call, as it does for
// a screen reader pressing a button.
static void emit(uint32_t kind, uint32_t id) {
    app.events = grow(app.events, &app.event_capacity, app.first_event + app.event_count + 1, sizeof *app.events);
    app.events[app.first_event + app.event_count++] = (BNEvent){ kind, id };
    PostMessageW(app.window, WM_NULL, 0, 0);
}

// ---- Layout ----

static bool grows(const Node *n, bool vertical) {
    switch (n->kind) {
        case BN_TEXT_FIELD: return !vertical;
        case BN_LIST: return true;
        case BN_SPACER: {
            Node *parent = node(n->parent);
            return parent && parent->kind == (vertical ? BN_COLUMN : BN_ROW);
        }
        case BN_COLUMN:
        case BN_ROW:
            for (size_t i = 0; i < n->count; i++)
                if (grows(node(n->children[i]), vertical)) return true;
            return false;
        default: return false;
    }
}

static SIZE text_size(Node *n) {
    SIZE size = { 0 };
    wchar_t *text = text_of(n->hwnd);
    HDC dc = GetDC(n->hwnd);
    HGDIOBJ old = SelectObject(dc, n->kind == BN_LABEL && n->look == 1 ? app.title : app.body);
    RECT r = { 0 };
    DrawTextW(dc, *text ? text : L" ", -1, &r, DT_CALCRECT | DT_SINGLELINE | (n->kind == BN_LABEL ? DT_NOPREFIX : DT_HIDEPREFIX));
    size.cx = *text ? r.right : 0;
    size.cy = r.bottom;
    SelectObject(dc, old);
    ReleaseDC(n->hwnd, dc);
    free(text);
    return size;
}

static int check_size(HWND hwnd, HDC dc) {
    SIZE size = { px(13), px(13) };
    HTHEME theme = OpenThemeData(hwnd, L"BUTTON");
    if (theme) {
        GetThemePartSize(theme, dc, BP_CHECKBOX, CBS_UNCHECKEDNORMAL, NULL, TS_DRAW, &size);
        CloseThemeData(theme);
    }
    return size.cx;
}

static void measure(Node *n) {
    if (is_stack(n)) {
        bool row = n->kind == BN_ROW;
        int along = 0, least = 0, across = 0, across_least = 0;
        for (size_t i = 0; i < n->count; i++) {
            Node *child = node(n->children[i]);
            measure(child);
            int gap = i ? px((int)n->spacing) : 0;
            along += gap + (row ? child->width : child->height);
            least += gap + child->min_width;
            across = larger(across, row ? child->height : child->width);
            across_least = larger(across_least, child->min_width);
        }
        int margins = 2 * px((int)n->padding);
        n->width = margins + (row ? along : across);
        n->min_width = margins + (row ? least : across_least);
        n->height = margins + (row ? across : along);
        return;
    }
    if (n->kind == BN_LIST) {
        for (size_t i = 0; i < n->count; i++) measure(node(n->children[i]));
        n->width = n->min_width = px(120);
        n->height = px(96);
        return;
    }
    if (n->kind == BN_TEXT_FIELD) {
        n->width = n->min_width = px(80);
        n->height = app.line_height + px(9);
        return;
    }
    if (n->width >= 0) return; // measured, and nothing changed since
    if (n->kind == BN_SPACER) {
        n->width = n->min_width = n->height = 0;
        return;
    }
    SIZE text = text_size(n);
    if (n->kind == BN_BUTTON) {
        n->width = text.cx + 2 * px(n->quiet ? 8 : 12);
        if (!n->quiet) n->width = larger(n->width, px(75));
        n->height = app.line_height + px(9);
        n->min_width = n->width;
        return;
    }
    n->width = text.cx;
    n->height = text.cy;
    if (n->kind == BN_CHECKBOX) {
        HDC dc = GetDC(n->hwnd);
        int box = check_size(n->hwnd, dc);
        ReleaseDC(n->hwnd, dc);
        n->width += box + px(4) + px(2);
        n->height = larger(n->height, box) + px(4);
    }
    n->min_width = smaller(n->width, px(40));
}

static int extent(const Node *n, bool vertical) { return vertical ? n->height : n->width; }

static void arrange(Node *n, RECT r);

static void arrange_stack(Node *n, RECT r) {
    bool vertical = n->kind == BN_COLUMN;
    InflateRect(&r, -px((int)n->padding), -px((int)n->padding));
    int growing = 0, slack = 0, total = 0;
    for (size_t i = 0; i < n->count; i++) {
        Node *child = node(n->children[i]);
        if (grows(child, vertical)) growing++;
        total += extent(child, vertical) + (i ? px((int)n->spacing) : 0);
        slack += vertical ? 0 : child->width - child->min_width;
    }
    int extra = (vertical ? r.bottom - r.top : r.right - r.left) - total;
    int at = vertical ? r.top : r.left;
    for (size_t i = 0; i < n->count; i++) {
        Node *child = node(n->children[i]);
        int size = extent(child, vertical);
        if (extra > 0 && grows(child, vertical)) {
            int share = extra / growing--;
            size += share;
            extra -= share;
        } else if (extra < 0 && !vertical && child->width > child->min_width) {
            // Long text gives way before anything else does.
            int give = child->width - child->min_width, cut = smaller(give, MulDiv(-extra, give, slack));
            size -= cut;
            extra += cut;
            slack -= give;
        }
        RECT place;
        if (vertical) {
            int width = is_stack(child) || grows(child, false) ? r.right - r.left : smaller(child->width, r.right - r.left);
            place = (RECT){ r.left, at, r.left + width, at + size };
        } else {
            int room = r.bottom - r.top;
            int height = child->kind == BN_COLUMN || grows(child, true) ? room : smaller(child->height, room);
            int top = r.top + (room - height) / 2;
            place = (RECT){ at, top, at + size, top + height };
        }
        arrange(child, place);
        at += size + px((int)n->spacing);
    }
}

static int row_height(Node *row) { return row->height + 2 * px(5); }

static void arrange_list(Node *n) {
    int width = n->frame.right - n->frame.left, height = n->frame.bottom - n->frame.top;
    n->content = 0;
    for (size_t i = 0; i < n->count; i++) n->content += row_height(node(n->children[i]));
    n->scroll = larger(0, smaller(n->scroll, n->content - height));
    if (n->content > height) width -= GetSystemMetricsForDpi(SM_CXVSCROLL, app.dpi);
    int top = -n->scroll;
    for (size_t i = 0; i < n->count; i++) {
        Node *row = node(n->children[i]);
        int inset = px(10), right = width - inset;
        if (!is_stack(row) && !grows(row, false)) right = smaller(right, inset + row->width);
        arrange(row, (RECT){ inset, top + px(5), larger(inset, right), top + px(5) + row->height });
        top += row_height(row);
    }
}

static void arrange(Node *n, RECT r) {
    n->frame = r;
    if (is_stack(n)) arrange_stack(n, r);
    if (n->kind == BN_LIST) {
        InflateRect(&n->frame, -px(2), -px(2)); // the frame around it is drawn by the window
        arrange_list(n);
    }
}

typedef struct {
    HWND host, after;
    HDWP batch;
    bool reorder;
} Pass;

static void commit(Node *n, Pass *pass);

static bool has_tab_stop(const Node *n) {
    if (n->kind == BN_BUTTON || n->kind == BN_CHECKBOX || n->kind == BN_TEXT_FIELD) return true;
    for (size_t i = 0; i < n->count; i++)
        if (has_tab_stop(node(n->children[i]))) return true;
    return false;
}

static void set_style(HWND hwnd, int index, LONG_PTR bits, bool on) {
    LONG_PTR now = GetWindowLongPtrW(hwnd, index), next = on ? now | bits : now & ~bits;
    if (now != next) SetWindowLongPtrW(hwnd, index, next);
}

static void commit_list(Node *n) {
    // Tab goes to the controls in the list, or to the list itself when there are none.
    bool inside = has_tab_stop(n);
    set_style(n->hwnd, GWL_EXSTYLE, WS_EX_CONTROLPARENT, inside);
    set_style(n->hwnd, GWL_STYLE, WS_TABSTOP, !inside);
    SCROLLINFO info = { sizeof info, SIF_PAGE | SIF_RANGE | SIF_POS };
    info.nMax = larger(0, n->content - 1);
    info.nPage = (UINT)(n->frame.bottom - n->frame.top);
    info.nPos = n->scroll;
    SetScrollInfo(n->hwnd, SB_VERT, &info, TRUE);
    Pass pass = { n->hwnd, HWND_TOP, BeginDeferWindowPos((int)n->count * 3 + 1), n->reorder };
    n->reorder = false;
    for (size_t i = 0; i < n->count; i++) commit(node(n->children[i]), &pass);
    if (pass.batch) EndDeferWindowPos(pass.batch);
    InvalidateRect(n->hwnd, NULL, TRUE);
}

static void commit(Node *n, Pass *pass) {
    if (is_stack(n)) {
        for (size_t i = 0; i < n->count; i++) commit(node(n->children[i]), pass);
        return;
    }
    if (!n->hwnd) return;
    if (GetParent(n->hwnd) != pass->host) SetParent(n->hwnd, pass->host);
    bool hidden = !(GetWindowLongPtrW(n->hwnd, GWL_STYLE) & WS_VISIBLE);
    if (hidden || pass->reorder || !EqualRect(&n->frame, &n->shown)) {
        UINT flags = SWP_NOACTIVATE | SWP_NOOWNERZORDER | (pass->reorder ? 0 : SWP_NOZORDER) | (hidden ? SWP_SHOWWINDOW : 0);
        RECT r = n->frame;
        int width = larger(0, r.right - r.left), height = larger(0, r.bottom - r.top);
        if (pass->batch) pass->batch = DeferWindowPos(pass->batch, n->hwnd, pass->after, r.left, r.top, width, height, flags);
        else SetWindowPos(n->hwnd, pass->after, r.left, r.top, width, height, flags);
        if (width != n->shown.right - n->shown.left || height != n->shown.bottom - n->shown.top) InvalidateRect(n->hwnd, NULL, TRUE);
        n->shown = n->frame;
    }
    pass->after = n->hwnd;
    if (n->kind == BN_LIST) commit_list(n);
}

static void layout(void) {
    app.needs_layout = false;
    Node *root = node(app.root);
    if (!root || IsIconic(app.window)) return;
    RECT client;
    GetClientRect(app.window, &client);
    measure(root);
    arrange(root, client);
    Pass pass = { app.window, HWND_TOP, BeginDeferWindowPos(16), app.reorder };
    app.reorder = false;
    commit(root, &pass);
    if (pass.batch) EndDeferWindowPos(pass.batch);
    InvalidateRect(app.window, NULL, TRUE);
}

static Node *list_around(HWND hwnd) {
    for (; hwnd && hwnd != app.window; hwnd = GetParent(hwnd)) {
        Node *n = node_of(hwnd);
        if (n && n->kind == BN_LIST) return n;
    }
    return NULL;
}

static void shift(Node *n, int by) {
    OffsetRect(&n->frame, 0, by);
    OffsetRect(&n->shown, 0, by);
    if (is_stack(n)) for (size_t i = 0; i < n->count; i++) shift(node(n->children[i]), by);
}

static void scroll_to(Node *list, int to) {
    to = larger(0, smaller(to, list->content - (list->frame.bottom - list->frame.top)));
    int by = list->scroll - to;
    if (!by) return;
    list->scroll = to;
    for (size_t i = 0; i < list->count; i++) shift(node(list->children[i]), by);
    ScrollWindowEx(list->hwnd, 0, by, NULL, NULL, NULL, NULL, SW_SCROLLCHILDREN | SW_INVALIDATE | SW_ERASE);
    SetScrollPos(list->hwnd, SB_VERT, to, TRUE);
    UpdateWindow(list->hwnd);
}

static void reveal(HWND hwnd) {
    Node *n = node_of(hwnd), *list = n ? list_around(GetParent(hwnd)) : NULL;
    if (!list) return;
    int height = list->frame.bottom - list->frame.top, margin = px(6);
    if (n->frame.top < margin) scroll_to(list, list->scroll + n->frame.top - margin);
    else if (n->frame.bottom > height - margin) scroll_to(list, list->scroll + n->frame.bottom - height + margin);
}

static void scroll_step(Node *list, UINT code) {
    int page = list->frame.bottom - list->frame.top, line = app.line_height + px(9);
    SCROLLINFO info = { sizeof info, SIF_TRACKPOS };
    switch (code) {
        case SB_LINEUP: scroll_to(list, list->scroll - line); break;
        case SB_LINEDOWN: scroll_to(list, list->scroll + line); break;
        case SB_PAGEUP: scroll_to(list, list->scroll - larger(line, page - line)); break;
        case SB_PAGEDOWN: scroll_to(list, list->scroll + larger(line, page - line)); break;
        case SB_TOP: scroll_to(list, 0); break;
        case SB_BOTTOM: scroll_to(list, list->content); break;
        case SB_THUMBTRACK:
        case SB_THUMBPOSITION:
            GetScrollInfo(list->hwnd, SB_VERT, &info);
            scroll_to(list, info.nTrackPos);
            break;
    }
}

static void scroll_wheel(Node *list, int delta) {
    UINT lines = 3;
    SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
    int page = list->frame.bottom - list->frame.top;
    int notch = lines == WHEEL_PAGESCROLL ? page : (int)lines * (app.line_height + px(1));
    list->wheel += delta * notch;
    int by = list->wheel / WHEEL_DELTA;
    list->wheel -= by * WHEEL_DELTA;
    scroll_to(list, list->scroll - by);
}

// ---- Drawing ----

static uint32_t premultiplied(COLORREF colour, uint32_t alpha) {
    return alpha << 24 | GetRValue(colour) * alpha / 255 << 16 | GetGValue(colour) * alpha / 255 << 8 | GetBValue(colour) * alpha / 255;
}

static uint32_t over(uint32_t top, uint32_t bottom) {
    uint32_t left = 255 - (top >> 24), out = 0;
    for (int shift = 0; shift < 32; shift += 8) out |= ((top >> shift & 255) + (bottom >> shift & 255) * left / 255) << shift;
    return out;
}

static COLORREF colour_of(uint32_t pixel) { return RGB(pixel >> 16 & 255, pixel >> 8 & 255, pixel & 255); }

static HBITMAP bitmap(int width, int height, uint32_t **pixels) {
    BITMAPINFO info = { .bmiHeader = { sizeof info.bmiHeader, width, -height, 1, 32, BI_RGB } };
    return CreateDIBSection(NULL, &info, DIB_RGB_COLORS, (void **)pixels, NULL, 0);
}

// A filled rectangle with smooth round corners and a thin border.
static void draw_panel(HDC dc, RECT r, uint32_t fill, uint32_t border) {
    int width = r.right - r.left, height = r.bottom - r.top;
    uint32_t *pixels;
    if (width <= 0 || height <= 0 || !RectVisible(dc, &r)) return;
    HBITMAP image = bitmap(width, height, &pixels);
    if (!image) return;
    float radius = (float)px(4), line = (float)hairline();
    for (int y = 0; y < height; y++) {
        for (int x = 0; x < width; x++) {
            float dx = (float)smaller(x, width - 1 - x) + 0.5f, dy = (float)smaller(y, height - 1 - y) + 0.5f;
            float edge = dx < dy ? dx : dy;
            if (dx < radius && dy < radius) {
                float a = radius - dx, b = radius - dy, square = a * a + b * b, root = radius;
                for (int i = 0; i < 6; i++) root = 0.5f * (root + square / root);
                edge = radius - root;
            }
            float inside = edge + 0.5f, inner = edge - line + 0.5f;
            inside = inside < 0 ? 0 : inside > 1 ? 1 : inside;
            inner = inner < 0 ? 0 : inner > 1 ? 1 : inner;
            uint32_t pixel = inner >= 1 ? fill : over(border, fill), out = 0;
            for (int shift = 0; shift < 32; shift += 8) {
                float mixed = (float)(pixel >> shift & 255) * (1 - inner) + (float)(fill >> shift & 255) * inner;
                out |= (uint32_t)(mixed * inside + 0.5f) << shift;
            }
            pixels[y * width + x] = out;
        }
    }
    HDC from = CreateCompatibleDC(dc);
    HGDIOBJ old = SelectObject(from, image);
    GdiAlphaBlend(dc, r.left, r.top, width, height, from, 0, 0, width, height, (BLENDFUNCTION){ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA });
    SelectObject(from, old);
    DeleteDC(from);
    DeleteObject(image);
}

// FillRect leaves holes in a glass window. This doesn't.
static void fill(HDC dc, RECT r, COLORREF colour) {
    uint32_t *pixel;
    HBITMAP image = bitmap(1, 1, &pixel);
    if (!image) return;
    *pixel = premultiplied(colour, 255);
    HDC from = CreateCompatibleDC(dc);
    HGDIOBJ old = SelectObject(from, image);
    GdiAlphaBlend(dc, r.left, r.top, r.right - r.left, r.bottom - r.top, from, 0, 0, 1, 1, (BLENDFUNCTION){ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA });
    SelectObject(from, old);
    DeleteDC(from);
    DeleteObject(image);
}

static void draw_panels(HDC dc, Node *n) {
    if (n->kind == BN_LIST) {
        RECT r = n->frame;
        InflateRect(&r, px(2), px(2));
        draw_panel(dc, r, premultiplied(app.field, 255), premultiplied(app.border, 255));
    }
    if (!is_stack(n)) return;
    if (n->glass && n->id != app.root) draw_panel(dc, n->frame, app.card, premultiplied(app.border, app.glass ? 128 : 255));
    for (size_t i = 0; i < n->count; i++) draw_panels(dc, node(n->children[i]));
}

// Controls ask for this too, to fill the corners around themselves.
static void draw_background(HDC dc) {
    RECT client;
    GetClientRect(app.window, &client);
    if (app.matting) {
        FillRect(dc, &client, app.matte_brush);
        return;
    }
    FillRect(dc, &client, app.glass ? GetStockObject(BLACK_BRUSH) : app.back_brush);
    if (node(app.root)) draw_panels(dc, node(app.root));
}

static void paint_window(void) {
    PAINTSTRUCT paint;
    HDC dc = BeginPaint(app.window, &paint);
    RECT client;
    uint32_t *pixels;
    GetClientRect(app.window, &client);
    HBITMAP image = bitmap(larger(1, client.right), larger(1, client.bottom), &pixels);
    if (image) {
        HDC from = CreateCompatibleDC(dc);
        HGDIOBJ old = SelectObject(from, image);
        draw_background(from);
        BitBlt(dc, 0, 0, client.right, client.bottom, from, 0, 0, SRCCOPY);
        SelectObject(from, old);
        DeleteDC(from);
        DeleteObject(image);
    }
    EndPaint(app.window, &paint);
}

static bool on_card(const Node *n) {
    for (Node *up = node(n->parent); up && up->id != app.root && is_stack(up); up = node(up->parent))
        if (up->glass) return true;
    return false;
}

static HBRUSH brush_behind(HWND hwnd) {
    if (app.matting) return app.matte_brush;
    Node *n = node_of(hwnd);
    if (n && n->kind == BN_TEXT_FIELD) return app.field_brush;
    if (n && on_card(n)) return app.card_brush;
    return GetParent(hwnd) == app.window ? app.back_brush : app.field_brush;
}

static bool on_glass(const Node *n) { return app.glass && n->kind != BN_TEXT_FIELD && n->kind != BN_LIST; }

// Windows' own controls don't know about transparency, so on a glass window they'd be drawn as
// solid boxes with see-through text. Let the control draw itself on black and on white: the
// difference between the two is how solid each pixel is. In a list there's no glass behind it.
static void paint_on_glass(Node *n) {
    PAINTSTRUCT paint;
    HDC dc = BeginPaint(n->hwnd, &paint);
    RECT r;
    GetClientRect(n->hwnd, &r);
    bool listed = GetParent(n->hwnd) != app.window;
    int passes = listed ? 1 : 2, drawn = 0;
    uint32_t *pixels[2] = { NULL, NULL };
    HBITMAP image[2] = { NULL, NULL };
    HDC from = CreateCompatibleDC(dc);
    for (; drawn < passes && r.right > 0 && r.bottom > 0; drawn++) {
        image[drawn] = bitmap(r.right, r.bottom, &pixels[drawn]);
        if (!image[drawn]) break;
        HGDIOBJ old = SelectObject(from, image[drawn]);
        app.matting = !listed;
        app.matte_brush = GetStockObject(drawn ? WHITE_BRUSH : BLACK_BRUSH);
        FillRect(from, &r, listed ? app.field_brush : app.matte_brush);
        CallWindowProcW(n->proc, n->hwnd, WM_PRINTCLIENT, (WPARAM)from, PRF_CLIENT | PRF_ERASEBKGND);
        app.matting = false;
        GdiFlush();
        SelectObject(from, old);
    }
    if (drawn == passes) {
        uint32_t under = on_card(n) ? app.card : 0;
        for (int i = 0; i < r.right * r.bottom; i++) {
            if (listed) {
                pixels[0][i] |= 0xff000000;
                continue;
            }
            // Smoothed text covers red, green and blue differently. Use the average for all three.
            int cover[3], all = 0;
            for (int c = 0; c < 3; c++) {
                cover[c] = 255 - (int)(pixels[1][i] >> 8 * c & 255) + (int)(pixels[0][i] >> 8 * c & 255);
                cover[c] = larger(0, smaller(255, cover[c]));
                all += cover[c];
            }
            all /= 3;
            uint32_t pixel = (uint32_t)all << 24;
            for (int c = 0; c < 3; c++)
                if (cover[c]) pixel |= (uint32_t)smaller(all, (int)(pixels[0][i] >> 8 * c & 255) * all / cover[c]) << 8 * c;
            pixels[0][i] = over(pixel, under);
        }
        HGDIOBJ old = SelectObject(from, image[0]);
        BitBlt(dc, 0, 0, r.right, r.bottom, from, 0, 0, SRCCOPY);
        SelectObject(from, old);
    }
    DeleteDC(from);
    for (int i = 0; i < 2; i++) if (image[i]) DeleteObject(image[i]);
    EndPaint(n->hwnd, &paint);
}

static void draw_field_top(Node *n) {
    RECT whole;
    POINT client = { 0, 0 };
    GetWindowRect(n->hwnd, &whole);
    ClientToScreen(n->hwnd, &client);
    int edge = GetSystemMetricsForDpi(SM_CXEDGE, app.dpi);
    RECT top = { edge, edge, whole.right - whole.left - edge, client.y - whole.top };
    HDC dc = GetWindowDC(n->hwnd);
    FillRect(dc, &top, app.field_brush);
    ReleaseDC(n->hwnd, dc);
}

// Windows draws the hint in a grey that's too dark to read on a dark field.
static void draw_hint(Node *n) {
    wchar_t hint[256] = { 0 };
    if (!app.dark || GetWindowTextLengthW(n->hwnd) || !SendMessageW(n->hwnd, EM_GETCUEBANNER, (WPARAM)hint, 256)) return;
    HDC dc = GetDC(n->hwnd);
    RECT r;
    SendMessageW(n->hwnd, EM_GETRECT, 0, (LPARAM)&r);
    HGDIOBJ old = SelectObject(dc, app.body);
    SetTextColor(dc, app.faint);
    SetBkColor(dc, app.field);
    HideCaret(n->hwnd);
    FillRect(dc, &r, app.field_brush);
    DrawTextW(dc, hint, -1, &r, DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    ShowCaret(n->hwnd);
    SelectObject(dc, old);
    ReleaseDC(n->hwnd, dc);
}

// The button draws its own frame and box. Its text is drawn here where Windows has no way to
// colour it: destructive buttons, and checkboxes and disabled buttons in dark mode.
static LRESULT draw_button(NMCUSTOMDRAW *draw) {
    Node *n = node_of(draw->hdr.hwndFrom);
    if (!n) return CDRF_DODEFAULT;
    bool disabled = !IsWindowEnabled(n->hwnd);
    if (n->kind == BN_BUTTON && !n->quiet && n->role != 2 && !(app.dark && disabled)) return CDRF_DODEFAULT;
    if (draw->dwDrawStage != (n->quiet ? CDDS_PREERASE : CDDS_PREPAINT)) return CDRF_DODEFAULT;
    if (n->quiet) {
        DrawThemeParentBackground(n->hwnd, draw->hdc, &draw->rc);
        if (draw->uItemState & (CDIS_HOT | CDIS_SELECTED))
            draw_panel(draw->hdc, draw->rc, premultiplied(app.text, draw->uItemState & CDIS_SELECTED ? 26 : 15), 0);
    }
    RECT r;
    GetClientRect(n->hwnd, &r);
    if (n->kind == BN_CHECKBOX) r.left += check_size(n->hwnd, draw->hdc) + px(4);
    wchar_t *text = text_of(n->hwnd);
    SetBkMode(draw->hdc, TRANSPARENT);
    SetTextColor(draw->hdc, disabled ? app.contrast ? GetSysColor(COLOR_GRAYTEXT) : app.faint : n->role == 2 ? app.red : app.text);
    HGDIOBJ old = SelectObject(draw->hdc, app.body);
    UINT format = DT_SINGLELINE | DT_VCENTER | DT_HIDEPREFIX | DT_END_ELLIPSIS | (n->kind == BN_BUTTON ? DT_CENTER : DT_LEFT);
    DrawTextW(draw->hdc, text, -1, &r, format);
    if (draw->uItemState & CDIS_FOCUS && !(SendMessageW(n->hwnd, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS)) {
        if (n->kind == BN_CHECKBOX) r.left -= px(2);
        else InflateRect(&r, -px(3), -px(3));
        SetTextColor(draw->hdc, app.text);
        DrawFocusRect(draw->hdc, &r);
    }
    SelectObject(draw->hdc, old);
    free(text);
    return CDRF_SKIPDEFAULT;
}

// ---- Appearance ----

static bool wants_dark(void) {
    DWORD light = 1, size = sizeof light;
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme",
                 RRF_RT_REG_DWORD, NULL, &light, &size);
    return !light;
}

// Windows has dark versions of its own controls but no documented way to ask for them. Notepad++
// and others do it like this. Where it's missing, the app stays light.
static bool allow_dark(void) {
    static int known = -1;
    static void (WINAPI *refresh)(void);
    if (known < 0) {
        known = 0;
        OSVERSIONINFOW version = { sizeof version };
        LONG (WINAPI *get_version)(OSVERSIONINFOW *) = (void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion");
        int (WINAPI *set_mode)(int) = (void *)GetProcAddress(GetModuleHandleW(L"uxtheme.dll"), MAKEINTRESOURCEA(135));
        if (get_version && !get_version(&version) && version.dwBuildNumber >= 18362 && set_mode) {
            refresh = (void *)GetProcAddress(GetModuleHandleW(L"uxtheme.dll"), MAKEINTRESOURCEA(104));
            set_mode(1);
            known = 1;
        }
    }
    if (refresh) refresh();
    return known;
}

static HFONT font(int percent, int weight) {
    NONCLIENTMETRICSW metrics = { sizeof metrics };
    SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof metrics, &metrics, 0, app.dpi);
    metrics.lfMessageFont.lfHeight = MulDiv(metrics.lfMessageFont.lfHeight, percent, 100);
    if (weight) metrics.lfMessageFont.lfWeight = weight;
    return CreateFontIndirectW(&metrics.lfMessageFont);
}

static void dress(Node *n) {
    if (!n->hwnd) return;
    bool field = n->kind == BN_TEXT_FIELD, list = n->kind == BN_LIST;
    SetWindowTheme(n->hwnd, !app.dark ? field || list ? L"Explorer" : NULL : field ? L"DarkMode_CFD" : L"DarkMode_Explorer", NULL);
    if (!list) SendMessageW(n->hwnd, WM_SETFONT, (WPARAM)(n->kind == BN_LABEL && n->look == 1 ? app.title : app.body), FALSE);
    if (field) SendMessageW(n->hwnd, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(px(4), px(4)));
    if (field) {
        // A layered child keeps its own solid surface on top of the glass.
        set_style(n->hwnd, GWL_EXSTYLE, WS_EX_LAYERED, app.glass);
        if (app.glass) SetLayeredWindowAttributes(n->hwnd, 0, 255, LWA_ALPHA);
    }
    n->width = -1;
}

static void restyle(void) {
    HIGHCONTRASTW contrast = { sizeof contrast };
    SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof contrast, &contrast, 0);
    app.contrast = contrast.dwFlags & HCF_HIGHCONTRASTON;
    app.dark = allow_dark() && !app.contrast && wants_dark();

    BOOL dark = app.dark;
    DwmSetWindowAttribute(app.window, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof dark);
    Node *root = node(app.root);
    int backdrop = root && root->glass && !app.contrast ? DWMSBT_TRANSIENTWINDOW : DWMSBT_NONE;
    app.glass = SUCCEEDED(DwmSetWindowAttribute(app.window, DWMWA_SYSTEMBACKDROP_TYPE, &backdrop, sizeof backdrop)) && backdrop != DWMSBT_NONE;
    MARGINS margins = app.glass ? (MARGINS){ -1, -1, -1, -1 } : (MARGINS){ 0 };
    if (FAILED(DwmExtendFrameIntoClientArea(app.window, &margins))) app.glass = false;

    app.back = app.dark ? RGB(32, 32, 32) : GetSysColor(app.contrast ? COLOR_WINDOW : COLOR_3DFACE);
    app.field = app.dark ? RGB(43, 43, 43) : GetSysColor(COLOR_WINDOW);
    app.text = app.dark ? RGB(255, 255, 255) : GetSysColor(COLOR_WINDOWTEXT);
    app.faint = app.dark ? RGB(160, 160, 160) : app.contrast ? app.text : RGB(96, 96, 96);
    app.red = app.dark ? RGB(255, 153, 164) : app.contrast ? app.text : RGB(196, 43, 28);
    app.border = app.dark ? RGB(61, 61, 61) : app.contrast ? app.text : RGB(217, 217, 217);
    app.card = app.contrast ? premultiplied(app.back, 255) : premultiplied(RGB(255, 255, 255), app.dark ? 13 : 179);
    if (!app.glass) app.card = over(app.card, premultiplied(app.back, 255));
    COLORREF caption = app.glass || app.contrast ? DWMWA_COLOR_DEFAULT : app.back;
    DwmSetWindowAttribute(app.window, DWMWA_CAPTION_COLOR, &caption, sizeof caption);

    HGDIOBJ old[] = { app.body, app.title, app.back_brush, app.field_brush, app.card_brush };
    app.body = font(100, 0);
    app.title = font(150, FW_SEMIBOLD);
    app.back_brush = CreateSolidBrush(app.back);
    app.field_brush = CreateSolidBrush(app.field);
    app.card_brush = CreateSolidBrush(colour_of(app.card));
    HDC dc = GetDC(app.window);
    HGDIOBJ before = SelectObject(dc, app.body);
    TEXTMETRICW metrics;
    GetTextMetricsW(dc, &metrics);
    app.line_height = metrics.tmHeight;
    SelectObject(dc, before);
    ReleaseDC(app.window, dc);

    for (size_t i = 0; i < app.capacity; i++) if (app.nodes[i]) dress(app.nodes[i]);
    for (size_t i = 0; i < sizeof old / sizeof *old; i++) if (old[i]) DeleteObject(old[i]);
    app.needs_layout = true;
    RedrawWindow(app.window, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN);
}

// ---- Starting and ending requests ----

// The dialogs block, and so does starting an app, so a request only gets noted down here. `bn_wait`
// starts it.
static void ask(Request request) {
    free(app.answer);
    app.answer = NULL;
    app.answer_length = 0;
    app.request = request;
}

static void forget_request(void) {
    for (size_t i = 0; i < app.request.count; i++) free(app.request.items[i]);
    free(app.request.items);
    free(app.request.text);
    free(app.request.message);
    app.request = (Request){ 0 };
}

// The dialog runs a loop of its own that keeps the window alive. It can't outlast `bn_wait`, so
// `bn_close` never finds one open.
static void start_request(void) {
    uint32_t (*run)(void) = app.request.run;
    app.request.run = NULL;
    // The window loses the focus before it hears that it's no longer active.
    if (IsChild(app.window, GetFocus())) app.last_focus = GetFocus();
    RedrawWindow(app.window, NULL, NULL, RDW_UPDATENOW | RDW_ALLCHILDREN);
    app.asking = true;
    uint32_t number = run();
    app.asking = false;
    KillTimer(app.window, DISMISS);
    forget_request();
    emit(BN_ANSWER, number);
}

static BOOL CALLBACK dismiss(HWND hwnd, LPARAM unused) {
    wchar_t class[8];
    if (GetAncestor(hwnd, GA_ROOTOWNER) != app.window || !IsWindowVisible(hwnd) || !IsWindowEnabled(hwnd)) return TRUE;
    if (!GetClassNameW(hwnd, class, 8) || wcscmp(class, L"#32770")) return TRUE;
    // A question on top of the dialog, such as whether to replace a file, can only be closed with No.
    if (GetWindow(hwnd, GW_OWNER) != app.window) PostMessageW(hwnd, TDM_CLICK_BUTTON, IDNO, 0);
    PostMessageW(hwnd, WM_CLOSE, 0, 0);
    return TRUE;
}

// The dialog on top has to go first and may not be up yet, so a timer keeps at it.
static void quit(void) {
    emit(BN_QUIT, 0);
    if (app.asking) SetTimer(app.window, DISMISS, 30, NULL);
}

// ---- Messages ----

static Node *primary(void) {
    HWND button = GetDlgItem(app.window, IDOK);
    return button && IsWindowEnabled(button) ? node_of(button) : NULL;
}

static void minimum_size(MINMAXINFO *info) {
    Node *root = node(app.root);
    if (!root) return;
    measure(root);
    RECT r = { 0, 0, root->min_width, root->height };
    AdjustWindowRectExForDpi(&r, (DWORD)GetWindowLongPtrW(app.window, GWL_STYLE), FALSE, 0, app.dpi);
    info->ptMinTrackSize = (POINT){ r.right - r.left, r.bottom - r.top };
}

// What the window and a list have in common: both hold controls.
static bool from_control(UINT message, WPARAM wparam, LPARAM lparam, LRESULT *result) {
    *result = 0;
    switch (message) {
        case WM_COMMAND: {
            Node *n = node_of((HWND)lparam);
            if (!n || app.setting) return true;
            if (n->kind == BN_TEXT_FIELD) { if (HIWORD(wparam) == EN_CHANGE) emit(BN_CHANGE, n->id); }
            else if (HIWORD(wparam) == BN_CLICKED) emit(n->kind == BN_CHECKBOX ? BN_CHANGE : BN_PRESS, n->id);
            return true;
        }
        case WM_NOTIFY:
            if (((NMHDR *)lparam)->code != NM_CUSTOMDRAW) return false;
            *result = draw_button((NMCUSTOMDRAW *)lparam);
            return true;
        case WM_CTLCOLOREDIT:
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORBTN: {
            Node *n = node_of((HWND)lparam);
            HBRUSH brush = brush_behind((HWND)lparam);
            LOGBRUSH solid;
            GetObjectW(brush, sizeof solid, &solid);
            SetBkColor((HDC)wparam, solid.lbColor);
            bool faint = n && ((n->kind == BN_LABEL && n->look == 2) || !IsWindowEnabled(n->hwnd));
            SetTextColor((HDC)wparam, faint ? app.faint : app.text);
            *result = (LRESULT)brush;
            return true;
        }
    }
    return false;
}

static LRESULT CALLBACK control_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    Node *n = node_of(hwnd);
    if (!n) return DefWindowProcW(hwnd, message, wparam, lparam);
    if (on_glass(n)) {
        if (message == WM_PAINT) {
            paint_on_glass(n);
            return 0;
        }
        if (message == WM_ERASEBKGND) return 1;
    }
    LRESULT result = CallWindowProcW(n->proc, hwnd, message, wparam, lparam);
    if (n->kind == BN_TEXT_FIELD) {
        // Windows puts the text at the top of the field. Move the top down to centre it.
        if (message == WM_NCCALCSIZE) {
            RECT *r = (RECT *)lparam;
            r->top += larger(0, r->bottom - r->top - app.line_height) / 2;
        }
        if (message == WM_NCPAINT) draw_field_top(n);
        if (message == WM_NCHITTEST) return HTCLIENT;
        if (message == WM_PAINT) draw_hint(n);
    }
    // Some of these draw straight to the screen.
    if (message == BM_SETSTATE || message == BM_SETCHECK || message == BM_SETSTYLE || message == WM_ENABLE || message == WM_SETTEXT
        || message == WM_SETFOCUS || message == WM_KILLFOCUS || message == WM_UPDATEUISTATE)
        if (on_glass(n)) InvalidateRect(hwnd, NULL, FALSE);
    return result;
}

static LRESULT CALLBACK list_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    Node *n = node_of(hwnd);
    LRESULT result;
    if (!n) return DefWindowProcW(hwnd, message, wparam, lparam);
    if (from_control(message, wparam, lparam, &result)) return result;
    switch (message) {
        case WM_ERASEBKGND: {
            RECT r;
            GetClientRect(hwnd, &r);
            if (app.matting) FillRect((HDC)wparam, &r, app.matte_brush);
            else fill((HDC)wparam, r, app.field);
            return 1;
        }
        case WM_PAINT: {
            PAINTSTRUCT paint;
            HDC dc = BeginPaint(hwnd, &paint);
            RECT r;
            GetClientRect(hwnd, &r);
            for (size_t i = 1; i < n->count; i++) {
                int top = node(n->children[i])->frame.top - px(5);
                RECT rule = { px(10), top, r.right - px(10), top + hairline() };
                if (RectVisible(dc, &rule)) fill(dc, rule, app.border);
            }
            if (GetFocus() == hwnd) DrawFocusRect(dc, &r);
            EndPaint(hwnd, &paint);
            return 0;
        }
        case WM_SETFOCUS:
        case WM_KILLFOCUS: InvalidateRect(hwnd, NULL, TRUE); break;
        case WM_GETDLGCODE: return DLGC_WANTARROWS;
        case WM_KEYDOWN:
            if (wparam == VK_UP) scroll_step(n, SB_LINEUP);
            if (wparam == VK_DOWN) scroll_step(n, SB_LINEDOWN);
            return 0;
        case WM_VSCROLL: scroll_step(n, LOWORD(wparam)); return 0;
        case WM_MOUSEWHEEL: scroll_wheel(n, GET_WHEEL_DELTA_WPARAM(wparam)); return 0;
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

static LRESULT CALLBACK window_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    LRESULT result;
    if (hwnd != app.window) return DefWindowProcW(hwnd, message, wparam, lparam);
    if (from_control(message, wparam, lparam, &result)) return result;
    switch (message) {
        case WM_CLOSE: quit(); return 0;
        case WM_ENDSESSION: if (wparam) quit(); return 0;
        case WM_TIMER: EnumThreadWindows(GetCurrentThreadId(), dismiss, 0); return 0;
        case WM_ERASEBKGND:
            // Its own background is drawn in WM_PAINT. This is a control asking what's behind it.
            if (WindowFromDC((HDC)wparam) != hwnd) draw_background((HDC)wparam);
            return 1;
        case WM_PAINT: paint_window(); return 0;
        case WM_SIZE:
            if (app.visible && wparam != SIZE_MINIMIZED) {
                layout();
                UpdateWindow(hwnd);
            }
            return 0;
        case WM_GETMINMAXINFO: minimum_size((MINMAXINFO *)lparam); return 0;
        case WM_DPICHANGED: {
            app.dpi = LOWORD(wparam);
            restyle();
            RECT *r = (RECT *)lparam;
            SetWindowPos(hwnd, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
            layout();
            return 0;
        }
        case WM_SETTINGCHANGE:
        case WM_SYSCOLORCHANGE:
        case WM_THEMECHANGED: restyle(); layout(); break;
        case WM_MOUSEWHEEL: {
            // The pointer may be over a list while the focus is elsewhere.
            Node *list = list_around(WindowFromPoint((POINT){ GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam) }));
            if (list) scroll_wheel(list, GET_WHEEL_DELTA_WPARAM(wparam));
            return 0;
        }
        case WM_ACTIVATE:
            if (LOWORD(wparam) == WA_INACTIVE && IsChild(hwnd, GetFocus())) app.last_focus = GetFocus();
            break;
        case WM_SETFOCUS:
            if (IsChild(hwnd, app.last_focus) && IsWindowEnabled(app.last_focus)) SetFocus(app.last_focus);
            return 0;
        case DM_GETDEFID: return GetDlgItem(hwnd, IDOK) ? MAKELRESULT(IDOK, DC_HASDEFID) : 0;
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

static void focus(HWND hwnd) {
    if (GetActiveWindow() == app.window) SetFocus(hwnd);
    else app.last_focus = hwnd;
}

// A control that goes away or is disabled must not take the keyboard with it.
static void pass_focus_on(HWND hwnd) {
    HWND now = GetFocus() ? GetFocus() : app.last_focus;
    if (!hwnd || now != hwnd) return;
    HWND next = GetNextDlgTabItem(app.window, hwnd, FALSE);
    focus(next && next != hwnd ? next : app.window);
}

static bool handle_key(const MSG *message) {
    if (message->message != WM_KEYDOWN) return false;
    HWND focused = GetFocus();
    Node *n = node_of(focused), *list = list_around(focused);
    if (message->wParam == VK_RETURN) {
        if (message->lParam & 1 << 30) return true; // held down
        if (n && n->kind == BN_TEXT_FIELD) emit(BN_SUBMIT, n->id);
        else if (n && n->kind == BN_BUTTON) emit(BN_PRESS, n->id);
        else if (primary()) emit(BN_PRESS, primary()->id);
        return true;
    }
    if (!list) return false;
    bool typing = n && n->kind == BN_TEXT_FIELD;
    switch (message->wParam) {
        case VK_PRIOR: scroll_step(list, SB_PAGEUP); return true;
        case VK_NEXT: scroll_step(list, SB_PAGEDOWN); return true;
        case VK_HOME: if (!typing) scroll_step(list, SB_TOP); return !typing;
        case VK_END: if (!typing) scroll_step(list, SB_BOTTOM); return !typing;
    }
    return false;
}

// ---- backend.h ----

uint32_t bn_open(const uint8_t *title, size_t length, uint32_t width, uint32_t height) {
    HINSTANCE module = GetModuleHandleW(NULL);
    // Today's look comes with version 6 of the common controls, which a program asks for in its
    // manifest. Blood writes that manifest and leaves this out, so borrow the one in shell32.
    wchar_t shell[MAX_PATH + 16];
    UINT end = GetSystemDirectoryW(shell, MAX_PATH);
    wcscpy(shell + end, L"\\shell32.dll");
    ACTCTXW styles = { .cbSize = sizeof styles, .dwFlags = ACTCTX_FLAG_RESOURCE_NAME_VALID, .lpSource = shell, .lpResourceName = MAKEINTRESOURCEW(124) };
    app.styles = CreateActCtxW(&styles);
    if (app.styles != INVALID_HANDLE_VALUE) ActivateActCtx(app.styles, &app.styles_cookie);

    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    CoCreateInstance(&CLSID_AccPropServices, NULL, CLSCTX_INPROC_SERVER, &IID_IAccPropServices, (void **)&app.names);

    WNDCLASSEXW window = { .cbSize = sizeof window, .lpfnWndProc = window_proc, .hInstance = module, .lpszClassName = L"BloodNativeWindow",
                           .hCursor = LoadCursorW(NULL, IDC_ARROW), .hIcon = LoadIconW(NULL, IDI_APPLICATION) };
    WNDCLASSEXW list = { .cbSize = sizeof list, .lpfnWndProc = list_proc, .hInstance = module, .lpszClassName = L"BloodNativeList",
                         .hCursor = LoadCursorW(NULL, IDC_ARROW) };
    RegisterClassExW(&window);
    RegisterClassExW(&list);
    wchar_t *name = wide(title, length, false);
    app.window = CreateWindowExW(0, L"BloodNativeWindow", name, WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT, 100, 100,
                                 NULL, NULL, module, NULL);
    free(name);
    if (!app.window) return 0;
    app.dpi = GetDpiForWindow(app.window);
    restyle();
    RECT r = { 0, 0, px((int)width), px((int)height) };
    AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, FALSE, 0, app.dpi);
    SetWindowPos(app.window, NULL, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    return 1;
}

void bn_create(uint32_t id, uint32_t kind) {
    app.nodes = grow(app.nodes, &app.capacity, (size_t)id + 1, sizeof *app.nodes);
    Node *n = calloc(1, sizeof *n);
    if (!n) abort();
    *n = (Node){ .id = id, .kind = kind, .width = -1, .reorder = true };
    app.nodes[id] = n;

    const wchar_t *class = NULL;
    // Each control is its own group, so the arrow keys don't move the focus.
    DWORD style = WS_CHILD | WS_CLIPSIBLINGS | WS_GROUP, extended = 0;
    switch (kind) {
        case BN_LABEL: class = L"STATIC"; style |= SS_LEFT | SS_NOPREFIX | SS_ENDELLIPSIS; break;
        case BN_BUTTON: class = L"BUTTON"; style |= BS_PUSHBUTTON | WS_TABSTOP; break;
        case BN_CHECKBOX: class = L"BUTTON"; style |= BS_AUTOCHECKBOX | WS_TABSTOP; break;
        case BN_TEXT_FIELD: class = L"EDIT"; style |= ES_AUTOHSCROLL | WS_TABSTOP; extended = WS_EX_CLIENTEDGE; break;
        case BN_LIST: class = L"BloodNativeList"; style |= WS_CLIPCHILDREN | WS_VSCROLL; break;
        default: return;
    }
    n->hwnd = CreateWindowExW(extended, class, L"", style, 0, 0, 0, 0, app.window, (HMENU)(UINT_PTR)100, GetModuleHandleW(NULL), NULL);
    if (!n->hwnd) return;
    SetWindowLongPtrW(n->hwnd, GWLP_USERDATA, id);
    if (kind == BN_TEXT_FIELD) {
        SendMessageW(n->hwnd, EM_SETLIMITTEXT, 0, 0);
        SHAutoComplete(n->hwnd, SHACF_AUTOAPPEND_FORCE_OFF | SHACF_AUTOSUGGEST_FORCE_OFF); // brings Ctrl+Backspace
    }
    if (kind != BN_LIST) n->proc = (WNDPROC)SetWindowLongPtrW(n->hwnd, GWLP_WNDPROC, (LONG_PTR)control_proc);
    dress(n);
}

void bn_set_text(uint32_t id, uint32_t property, const uint8_t *text, size_t length) {
    Node *n = node(id);
    if (!n || !n->hwnd) return;
    wchar_t *value = wide(text, length, n->kind == BN_BUTTON || n->kind == BN_CHECKBOX);
    app.setting = true;
    if (property == BN_HINT) {
        SendMessageW(n->hwnd, EM_SETCUEBANNER, TRUE, (LPARAM)value);
        // It's also what a screen reader calls the field.
        if (app.names) IAccPropServices_SetHwndPropStr(app.names, n->hwnd, (DWORD)OBJID_CLIENT, CHILDID_SELF, PROPID_ACC_NAME, value);
    } else if (n->kind == BN_TEXT_FIELD) {
        DWORD start = 0, end = 0;
        SendMessageW(n->hwnd, EM_GETSEL, (WPARAM)&start, (LPARAM)&end);
        SetWindowTextW(n->hwnd, value);
        SendMessageW(n->hwnd, EM_SETSEL, start, end); // clamped to the new text
        SendMessageW(n->hwnd, EM_SCROLLCARET, 0, 0);
    } else {
        SetWindowTextW(n->hwnd, value);
        n->width = -1;
        app.needs_layout = true;
    }
    app.setting = false;
    free(value);
}

void bn_set_number(uint32_t id, uint32_t property, uint32_t value) {
    Node *n = node(id);
    if (!n) return;
    app.needs_layout = true;
    switch (property) {
        case BN_ENABLED:
            if (!value) pass_focus_on(n->hwnd);
            EnableWindow(n->hwnd, value != 0);
            break;
        case BN_CHECKED: SendMessageW(n->hwnd, BM_SETCHECK, value ? BST_CHECKED : BST_UNCHECKED, 0); break;
        case BN_ROLE:
            n->role = value;
            SetWindowLongPtrW(n->hwnd, GWLP_ID, value == 1 ? IDOK : 100);
            SendMessageW(n->hwnd, BM_SETSTYLE, value == 1 ? BS_DEFPUSHBUTTON : BS_PUSHBUTTON, TRUE);
            break;
        case BN_QUIET: n->quiet = value != 0; n->width = -1; InvalidateRect(n->hwnd, NULL, TRUE); break;
        case BN_LOOK: n->look = value; dress(n); break;
        case BN_SPACING: n->spacing = value; break;
        case BN_PADDING: n->padding = value; break;
        case BN_GLASS:
            // Windows has no glass buttons, so they keep their normal look.
            n->glass = value != 0;
            if (id == app.root) restyle();
            break;
    }
}

static void detach(Node *n) {
    Node *parent = node(n->parent);
    if (!parent) return;
    for (size_t i = 0; i < parent->count; i++) {
        if (parent->children[i] != n->id) continue;
        memmove(parent->children + i, parent->children + i + 1, (--parent->count - i) * sizeof *parent->children);
        return;
    }
}

void bn_place(uint32_t parent, uint32_t id, uint32_t index) {
    Node *n = node(id), *into = node(parent);
    if (!n) return;
    detach(n);
    n->parent = parent;
    app.needs_layout = true;
    if (!into) {
        app.root = id;
        if (n->glass) restyle();
        return;
    }
    into->children = grow(into->children, &into->capacity, into->count + 1, sizeof *into->children);
    size_t at = index < into->count ? index : into->count;
    memmove(into->children + at + 1, into->children + at, (into->count++ - at) * sizeof *into->children);
    into->children[at] = id;
    while (into && into->kind != BN_LIST) into = node(into->parent);
    if (into) into->reorder = true;
    else app.reorder = true;
}

void bn_remove(uint32_t id) {
    Node *n = node(id);
    if (!n) return;
    detach(n);
    pass_focus_on(n->hwnd);
    if (n->kind == BN_LIST) {
        for (size_t i = 0; i < app.capacity; i++) {
            Node *inside = app.nodes[i];
            if (inside && inside->hwnd && IsChild(n->hwnd, inside->hwnd)) {
                pass_focus_on(inside->hwnd);
                SetWindowLongPtrW(inside->hwnd, GWLP_WNDPROC, (LONG_PTR)inside->proc);
                inside->hwnd = NULL;
            }
        }
    }
    if (n->hwnd && app.names && n->kind == BN_TEXT_FIELD)
        IAccPropServices_ClearHwndProps(app.names, n->hwnd, (DWORD)OBJID_CLIENT, CHILDID_SELF, &PROPID_ACC_NAME, 1);
    if (n->hwnd) DestroyWindow(n->hwnd);
    app.nodes[id] = NULL;
    free(n->children);
    free(n);
    app.needs_layout = true;
}

static Node *first_field(Node *n) {
    if (n->kind == BN_TEXT_FIELD && IsWindowEnabled(n->hwnd)) return n;
    for (size_t i = 0; i < n->count; i++) {
        Node *found = first_field(node(n->children[i]));
        if (found) return found;
    }
    return NULL;
}

void bn_show(void) {
    Node *root = node(app.root), *field = root ? first_field(root) : NULL;
    MONITORINFO monitor = { sizeof monitor };
    MINMAXINFO least = { 0 };
    RECT r;
    GetMonitorInfoW(MonitorFromWindow(app.window, MONITOR_DEFAULTTONEAREST), &monitor);
    GetWindowRect(app.window, &r);
    minimum_size(&least);
    int width = larger(r.right - r.left, least.ptMinTrackSize.x), height = larger(r.bottom - r.top, least.ptMinTrackSize.y);
    RECT work = monitor.rcWork;
    SetWindowPos(app.window, NULL, work.left + (work.right - work.left - width) / 2, work.top + larger(0, (work.bottom - work.top - height) / 2),
                 width, height, SWP_NOZORDER | SWP_NOACTIVATE);
    app.visible = true;
    layout();
    app.last_focus = field ? field->hwnd : GetNextDlgTabItem(app.window, NULL, FALSE);
    ShowWindow(app.window, background() ? SW_SHOWNOACTIVATE : SW_SHOWNORMAL);
    if (!background()) SetForegroundWindow(app.window);
}

void bn_focus(uint32_t id) {
    Node *n = node(id);
    if (!n || !n->hwnd || GetFocus() == n->hwnd) return;
    if (app.needs_layout) layout();
    focus(n->hwnd);
    reveal(n->hwnd);
}

void bn_wait(BNEvent *event) {
    if (app.needs_layout) layout();
    while (!app.event_count) {
        if (app.request.run) {
            start_request();
            continue;
        }
        MSG message;
        if (GetMessageW(&message, NULL, 0, 0) <= 0) {
            *event = (BNEvent){ BN_QUIT, 0 };
            return;
        }
        if (handle_key(&message)) continue;
        bool tab = message.message == WM_KEYDOWN && message.wParam == VK_TAB;
        if (!IsDialogMessageW(app.window, &message)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if (tab) reveal(GetFocus());
        if (app.needs_layout) layout();
    }
    *event = app.events[app.first_event++];
    if (!--app.event_count) app.first_event = 0;
}

size_t bn_read_text(uint32_t id, uint8_t *buffer, size_t capacity) {
    Node *n = node(id);
    if (!n || !n->hwnd) return 0;
    wchar_t *text = text_of(n->hwnd);
    int length = (int)wcslen(text);
    int size = length ? WideCharToMultiByte(CP_UTF8, 0, text, length, NULL, 0, NULL, NULL) : 0;
    if (size && (size_t)size <= capacity) WideCharToMultiByte(CP_UTF8, 0, text, length, (char *)buffer, size, NULL, NULL);
    free(text);
    return (size_t)size;
}

uint32_t bn_read_checked(uint32_t id) {
    Node *n = node(id);
    return n && SendMessageW(n->hwnd, BM_GETCHECK, 0, 0) == BST_CHECKED;
}

void bn_close(void) {
    HWND window = app.window;
    app.window = NULL;
    DestroyWindow(window);
    for (size_t i = 0; i < app.capacity; i++) {
        if (!app.nodes[i]) continue;
        free(app.nodes[i]->children);
        free(app.nodes[i]);
    }
    free(app.nodes);
    free(app.events);
    forget_request();
    free(app.answer);
    HGDIOBJ owned[] = { app.body, app.title, app.back_brush, app.field_brush, app.card_brush };
    for (size_t i = 0; i < sizeof owned / sizeof *owned; i++) DeleteObject(owned[i]);
    if (app.names) IAccPropServices_Release(app.names);
    CoUninitialize();
    if (app.styles_cookie) DeactivateActCtx(0, app.styles_cookie);
    if (app.styles != INVALID_HANDLE_VALUE) ReleaseActCtx(app.styles);
    memset(&app, 0, sizeof app);
}

// ---- Requests ----

static void add_answer(const wchar_t *text, int length, bool end) {
    int size = length ? WideCharToMultiByte(CP_UTF8, 0, text, length, NULL, 0, NULL, NULL) : 0;
    app.answer = realloc(app.answer, app.answer_length + (size_t)size + 1);
    if (!app.answer) abort();
    if (size) WideCharToMultiByte(CP_UTF8, 0, text, length, app.answer + app.answer_length, size, NULL, NULL);
    app.answer_length += (size_t)size;
    if (end) app.answer[app.answer_length++] = 0;
}

static wchar_t **split(const uint8_t *texts, size_t length, bool titles, size_t *count) {
    wchar_t **items = NULL;
    size_t capacity = 0;
    *count = 0;
    for (const uint8_t *end; length && (end = memchr(texts, 0, length)); texts = end + 1) {
        size_t size = (size_t)(end - texts);
        items = grow(items, &capacity, *count + 1, sizeof *items);
        items[(*count)++] = wide(texts, size, titles);
        length -= size + 1;
    }
    return items;
}

static uint32_t run_alert(void) {
    Request *r = &app.request;
    // Only version 6 of the common controls has it, so the program can't link to it. See bn_open.
    HMODULE controls = LoadLibraryW(L"comctl32.dll");
    HRESULT (WINAPI *show)(const TASKDIALOGCONFIG *, int *, int *, BOOL *) = controls ? (void *)GetProcAddress(controls, "TaskDialogIndirect") : NULL;
    TASKDIALOG_BUTTON *buttons = calloc(r->count + 1, sizeof *buttons);
    if (!buttons) abort();
    enum { FIRST = 100 };
    TASKDIALOGCONFIG config = { .cbSize = sizeof config, .hwndParent = app.window };
    for (size_t i = 0; i < r->count; i++) {
        size_t label = (i + 1) % r->count; // Cancel comes last
        buttons[i] = (TASKDIALOG_BUTTON){ label ? FIRST + (int)label : IDCANCEL, r->items[label] };
        if (label == r->primary) config.nDefaultButton = buttons[i].nButtonID;
    }
    wchar_t *caption = text_of(app.window);
    config.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW | TDF_SIZE_TO_CONTENT;
    config.pszWindowTitle = caption;
    config.pszMainIcon = r->kind == BN_ERROR ? TD_ERROR_ICON : r->kind == BN_WARNING ? TD_WARNING_ICON : TD_INFORMATION_ICON;
    config.pszMainInstruction = r->text;
    config.pszContent = *r->message ? r->message : NULL;
    config.cButtons = (UINT)r->count;
    config.pButtons = buttons;
    int pressed = 0;
    if (!show || FAILED(show(&config, &pressed, NULL, NULL))) pressed = 0;
    free(caption);
    free(buttons);
    if (controls) FreeLibrary(controls);
    return pressed > FIRST ? (uint32_t)(pressed - FIRST) : 0;
}

void bn_alert(uint32_t style, const uint8_t *title, size_t title_length, const uint8_t *message, size_t message_length,
              const uint8_t *labels, size_t labels_length, const uint32_t *roles, size_t count) {
    Request request = { .run = run_alert, .kind = style, .text = wide(title, title_length, false), .message = wide(message, message_length, false) };
    request.items = split(labels, labels_length, true, &request.count);
    for (size_t i = 0; i < count; i++) if (roles[i] == 1) request.primary = i;
    ask(request);
}

static wchar_t *path_of(IShellItem *item) {
    wchar_t *path = NULL;
    if (item) IShellItem_GetDisplayName(item, SIGDN_FILESYSPATH, &path);
    return path;
}

static bool allowed(const wchar_t *path) {
    int length = (int)wcslen(path);
    for (size_t i = 0; i < app.request.count; i++) {
        int size = (int)wcslen(app.request.items[i]), at = length - size;
        if (at > 0 && path[at - 1] == L'.' && CompareStringOrdinal(path + at, size, app.request.items[i], size, TRUE) == CSTR_EQUAL) return true;
    }
    return false;
}

static HRESULT STDMETHODCALLTYPE events_query(IFileDialogEvents *self, REFIID id, void **out) {
    bool known = IsEqualIID(id, &IID_IUnknown) || IsEqualIID(id, &IID_IFileDialogEvents);
    *out = known ? self : NULL;
    return known ? S_OK : E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE events_count(IFileDialogEvents *self) { return 1; }

// The dialog hides files with other extensions, but still takes one whose name is typed.
static HRESULT STDMETHODCALLTYPE events_ok(IFileDialogEvents *self, IFileDialog *dialog) {
    IFileOpenDialog *open = NULL;
    IShellItemArray *items = NULL;
    DWORD count = 0;
    bool fine = SUCCEEDED(IFileDialog_QueryInterface(dialog, &IID_IFileOpenDialog, (void **)&open))
        && SUCCEEDED(IFileOpenDialog_GetResults(open, &items)) && SUCCEEDED(IShellItemArray_GetCount(items, &count));
    for (DWORD i = 0; fine && i < count; i++) {
        IShellItem *item = NULL;
        IShellItemArray_GetItemAt(items, i, &item);
        wchar_t *path = path_of(item);
        fine = path && allowed(path);
        CoTaskMemFree(path);
        if (item) IShellItem_Release(item);
    }
    if (items) IShellItemArray_Release(items);
    if (open) IFileOpenDialog_Release(open);
    if (!fine) MessageBeep(MB_ICONWARNING);
    return fine ? S_OK : S_FALSE;
}
static HRESULT STDMETHODCALLTYPE events_folder(IFileDialogEvents *self, IFileDialog *dialog, IShellItem *folder) { return S_OK; }
static HRESULT STDMETHODCALLTYPE events_change(IFileDialogEvents *self, IFileDialog *dialog) { return S_OK; }
static HRESULT STDMETHODCALLTYPE events_sharing(IFileDialogEvents *self, IFileDialog *dialog, IShellItem *item, FDE_SHAREVIOLATION_RESPONSE *out) { return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE events_replace(IFileDialogEvents *self, IFileDialog *dialog, IShellItem *item, FDE_OVERWRITE_RESPONSE *out) { return E_NOTIMPL; }

static IFileDialogEventsVtbl events_table = {
    .QueryInterface = events_query, .AddRef = events_count, .Release = events_count,
    .OnFileOk = events_ok, .OnFolderChanging = events_folder, .OnFolderChange = events_change, .OnSelectionChange = events_change,
    .OnShareViolation = events_sharing, .OnTypeChange = events_change, .OnOverwrite = events_replace,
};
static IFileDialogEvents picker_events = { &events_table };

static void limit_picker(IFileDialog *dialog) {
    size_t length = 1;
    for (size_t i = 0; i < app.request.count; i++) length += wcslen(app.request.items[i]) + 4;
    wchar_t *pattern = calloc(length, sizeof *pattern);
    if (!pattern) abort();
    for (size_t i = 0; i < app.request.count; i++) {
        wcscat(pattern, i ? L";*." : L"*.");
        wcscat(pattern, app.request.items[i]);
    }
    COMDLG_FILTERSPEC filter = { pattern, pattern };
    IFileDialog_SetFileTypes(dialog, 1, &filter);
    free(pattern);
}

static void add_path(IShellItem *item) {
    wchar_t *path = path_of(item);
    if (path) add_answer(path, (int)wcslen(path), true);
    CoTaskMemFree(path);
    if (item) IShellItem_Release(item);
}

static uint32_t run_picker(void) {
    Request *r = &app.request;
    bool save = r->kind == BN_PICK_SAVE;
    IFileDialog *dialog = NULL;
    if (FAILED(CoCreateInstance(save ? &CLSID_FileSaveDialog : &CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER,
                                save ? &IID_IFileSaveDialog : &IID_IFileOpenDialog, (void **)&dialog))) return 0;
    FILEOPENDIALOGOPTIONS options = 0;
    IFileDialog_GetOptions(dialog, &options);
    options |= FOS_FORCEFILESYSTEM | FOS_NOCHANGEDIR | FOS_PATHMUSTEXIST;
    if (save) options |= FOS_OVERWRITEPROMPT | (r->count ? FOS_STRICTFILETYPES : 0);
    else options |= FOS_FILEMUSTEXIST;
    if (r->kind == BN_PICK_FILES) options |= FOS_ALLOWMULTISELECT;
    if (r->kind == BN_PICK_FOLDER) options |= FOS_PICKFOLDERS;
    IFileDialog_SetOptions(dialog, options);
    if (r->count) limit_picker(dialog);
    if (r->count && save) IFileDialog_SetDefaultExtension(dialog, r->items[0]);
    if (save) IFileDialog_SetFileName(dialog, r->text);
    DWORD cookie = 0;
    if (r->count && !save) IFileDialog_Advise(dialog, &picker_events, &cookie);

    IShellItem *item = NULL;
    IShellItemArray *items = NULL;
    DWORD count = 0;
    if (FAILED(IFileDialog_Show(dialog, app.window))) {
        // Cancelled, or it couldn't be shown.
    } else if (save) {
        if (SUCCEEDED(IFileDialog_GetResult(dialog, &item))) add_path(item);
    } else if (SUCCEEDED(IFileOpenDialog_GetResults((IFileOpenDialog *)dialog, &items))) {
        IShellItemArray_GetCount(items, &count);
        for (DWORD i = 0; i < count; i++) if (SUCCEEDED(IShellItemArray_GetItemAt(items, i, &item))) add_path(item);
        IShellItemArray_Release(items);
    }
    if (cookie) IFileDialog_Unadvise(dialog, cookie);
    IFileDialog_Release(dialog);
    return app.answer_length > 0;
}

void bn_pick(uint32_t kind, const uint8_t *name, size_t name_length, const uint8_t *extensions, size_t extensions_length) {
    Request request = { .run = run_picker, .kind = kind, .text = wide(name, name_length, false) };
    request.items = split(extensions, extensions_length, false, &request.count);
    ask(request);
}

// Another program may be using it for a moment.
static bool open_clipboard(void) {
    for (int i = 0; i < 10; i++) {
        if (OpenClipboard(app.window)) return true;
        Sleep(10);
    }
    return false;
}

void bn_write_clipboard(const uint8_t *text, size_t length) {
    wchar_t *value = wide(text, length, false);
    size_t size = wcslen(value), at = 0;
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, (size * 2 + 1) * sizeof *value);
    wchar_t *out = memory ? GlobalLock(memory) : NULL;
    if (!out) abort();
    for (size_t i = 0; i < size; i++) {
        if (value[i] == L'\n' && (!i || value[i - 1] != L'\r')) out[at++] = L'\r';
        out[at++] = value[i];
    }
    out[at] = 0;
    GlobalUnlock(memory);
    free(value);
    if (open_clipboard()) {
        EmptyClipboard();
        if (SetClipboardData(CF_UNICODETEXT, memory)) memory = NULL; // Windows owns it now
        CloseClipboard();
    }
    if (memory) GlobalFree(memory);
}

void bn_read_clipboard(void) {
    ask((Request){ 0 });
    uint32_t found = 0;
    if (open_clipboard()) {
        HANDLE memory = GetClipboardData(CF_UNICODETEXT);
        const wchar_t *text = memory ? GlobalLock(memory) : NULL;
        if (text) {
            size_t length = wcsnlen(text, GlobalSize(memory) / sizeof *text), size = 0;
            wchar_t *lines = calloc(length + 1, sizeof *lines);
            if (!lines) abort();
            for (size_t i = 0; i < length; i++)
                if (text[i] != L'\r' || i + 1 == length || text[i + 1] != L'\n') lines[size++] = text[i];
            add_answer(lines, (int)size, false);
            free(lines);
            GlobalUnlock(memory);
            found = 1;
        }
        CloseClipboard();
    }
    emit(BN_ANSWER, found);
}

static uint32_t run_launch(void) {
    SHELLEXECUTEINFOW info = { .cbSize = sizeof info, .fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI, .hwnd = app.window, .nShow = SW_SHOWNORMAL };
    if (app.request.kind == BN_LAUNCH_URL) {
        info.lpFile = app.request.text;
        return ShellExecuteExW(&info) != 0;
    }
    // Given a name, Windows searches for a program to match. An item is that file and nothing else,
    // and there isn't one for a file that doesn't exist.
    DWORD size = GetFullPathNameW(app.request.text, 0, NULL, NULL);
    wchar_t *path = calloc((size_t)size + 1, sizeof *path);
    if (!path) abort();
    if (size && GetFullPathNameW(app.request.text, size, path, NULL)) info.lpIDList = ILCreateFromPathW(path);
    free(path);
    if (!info.lpIDList) return 0;
    info.fMask |= SEE_MASK_IDLIST;
    BOOL opened = ShellExecuteExW(&info);
    ILFree(info.lpIDList);
    return opened != 0;
}

void bn_launch(uint32_t kind, const uint8_t *target, size_t length) {
    ask((Request){ .run = run_launch, .kind = kind, .text = wide(target, length, false) });
}

size_t bn_read_answer(uint8_t *buffer, size_t capacity) {
    if (app.answer_length && app.answer_length <= capacity) memcpy(buffer, app.answer, app.answer_length);
    return app.answer_length;
}
