#include "overlay.h"

#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>

namespace bulk_refine::ui {
namespace {

constexpr wchar_t panel_class[] = L"BulkRefinePanel";

// The smithy menus use near-black panels, hairline bronze rules, warm off-white
// text and gold refinement levels.
constexpr COLORREF background = RGB(15, 13, 11);
constexpr COLORREF raised = RGB(26, 23, 19);
constexpr COLORREF edge = RGB(92, 77, 52);
constexpr COLORREF faint = RGB(52, 46, 38);
constexpr COLORREF gold = RGB(206, 172, 110);
constexpr COLORREF text = RGB(234, 226, 210);
constexpr COLORREF dim = RGB(148, 139, 124);
constexpr COLORREF crimson = RGB(176, 50, 42);
constexpr BYTE opacity = 240;

class Gdi {
public:
    explicit Gdi(HGDIOBJ object) : object_(object) {}
    ~Gdi() { if (object_) DeleteObject(object_); }
    Gdi(const Gdi&) = delete;
    Gdi& operator=(const Gdi&) = delete;
    operator HGDIOBJ() const { return object_; }
    HFONT font() const { return static_cast<HFONT>(object_); }
private:
    HGDIOBJ object_;
};

double ScaleFor(HWND owner) {
    RECT client{};
    GetClientRect(owner, &client);
    const double dpi = GetDpiForWindow(owner) / 96.0;
    const double height = (client.bottom - client.top) / 1080.0;
    return std::clamp(std::max(dpi, height), 0.75, 4.0);
}

HGDIOBJ MakeFont(double px, int weight, const wchar_t* face) {
    return CreateFontW(-static_cast<int>(std::lround(px)), 0, 0, 0, weight, FALSE, FALSE, FALSE,
                       DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                       DEFAULT_PITCH, face);
}

struct Panel {
    explicit Panel(HWND owner_window)
        : owner(owner_window), scale(ScaleFor(owner_window)),
          title(MakeFont(26 * scale, FW_NORMAL, L"Georgia")),
          body(MakeFont(17 * scale, FW_NORMAL, L"Segoe UI")),
          strong(MakeFont(17 * scale, FW_SEMIBOLD, L"Segoe UI")),
          small(MakeFont(13 * scale, FW_NORMAL, L"Segoe UI")),
          level(MakeFont(20 * scale, FW_NORMAL, L"Georgia")) {}
    virtual ~Panel() = default;

    HWND window = nullptr;
    HWND owner;
    double scale;
    bool activates = false;
    Gdi title, body, strong, small, level;

    int S(double value) const { return static_cast<int>(std::lround(value * scale)); }

    virtual void Paint(HDC dc, const RECT& client) = 0;
    virtual void Click(POINT) {}
    virtual bool Key(WPARAM) { return false; }
    virtual void Wheel(int) {}
    virtual void Timer() {}
    virtual void Destroyed() {}
};

void Fill(HDC dc, RECT rect, COLORREF color) {
    SetDCBrushColor(dc, color);
    FillRect(dc, &rect, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
}

void Frame(HDC dc, RECT rect, COLORREF color, int width = 1) {
    for (int i = 0; i < width; ++i) {
        SetDCBrushColor(dc, color);
        FrameRect(dc, &rect, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        InflateRect(&rect, -1, -1);
    }
}

void Line(HDC dc, int x0, int y0, int x1, int y1, COLORREF color, int width) {
    Gdi pen(CreatePen(PS_SOLID, width, color));
    const auto old = SelectObject(dc, pen);
    MoveToEx(dc, x0, y0, nullptr);
    LineTo(dc, x1, y1);
    SelectObject(dc, old);
}

void Text(HDC dc, const std::wstring& value, RECT rect, HFONT font, COLORREF color, UINT format) {
    const auto old = SelectObject(dc, font);
    SetTextColor(dc, color);
    DrawTextW(dc, value.c_str(), static_cast<int>(value.size()), &rect,
              format | DT_SINGLELINE | DT_NOPREFIX | DT_VCENTER);
    SelectObject(dc, old);
}

int TextWidth(HDC dc, const std::wstring& value, HFONT font) {
    const auto old = SelectObject(dc, font);
    SIZE size{};
    GetTextExtentPoint32W(dc, value.c_str(), static_cast<int>(value.size()), &size);
    SelectObject(dc, old);
    return size.cx;
}

// The panel border: a hairline frame with a brighter rule across the top.
void Chrome(const Panel& panel, HDC dc, const RECT& client) {
    Fill(dc, client, background);
    Frame(dc, client, edge);
    RECT top{client.left, client.top, client.right, client.top + panel.S(2)};
    Fill(dc, top, gold);
}

// A face button is a solid disc with a cut-out symbol, like the game's own
// prompts. Keys and stick clicks are outlined caps with a text label.
enum class Face { none, cross, circle, letter };

struct Prompt {
    const wchar_t* label;
    Face face = Face::none;
};

Prompt ConfirmPrompt(Prompts prompts) {
    switch (prompts) {
    case Prompts::playstation: return {L"", Face::cross};
    case Prompts::xbox: return {L"A", Face::letter};
    default: return {L"Enter"};
    }
}

Prompt BackPrompt(Prompts prompts) {
    switch (prompts) {
    case Prompts::playstation: return {L"", Face::circle};
    case Prompts::xbox: return {L"B", Face::letter};
    default: return {L"Esc"};
    }
}

// GDI shapes are not antialiased, so the disc is drawn four times larger and
// filtered down onto the panel.
int FaceButton(const Panel& panel, HDC dc, const Prompt& prompt, int x, int center,
               COLORREF color, COLORREF backdrop) {
    constexpr int oversample = 4;
    const int size = panel.S(24);
    const int big = size * oversample;
    const HDC canvas = CreateCompatibleDC(dc);
    Gdi bitmap(CreateCompatibleBitmap(dc, big, big));
    const auto old_bitmap = SelectObject(canvas, bitmap);
    Fill(canvas, {0, 0, big, big}, backdrop);

    Gdi disc(CreateSolidBrush(color));
    const auto old_brush = SelectObject(canvas, disc);
    const auto old_pen = SelectObject(canvas, GetStockObject(NULL_PEN));
    Ellipse(canvas, 0, 0, big + 1, big + 1);

    const LOGBRUSH ink{BS_SOLID, background, 0};
    Gdi stroke(ExtCreatePen(PS_GEOMETRIC | PS_SOLID | PS_ENDCAP_ROUND | PS_JOIN_ROUND,
                            big * 11 / 100, &ink, 0, nullptr));
    SelectObject(canvas, stroke);
    SelectObject(canvas, GetStockObject(NULL_BRUSH));
    switch (prompt.face) {
    case Face::cross: {
        const int near_edge = big * 32 / 100;
        const int far_edge = big - near_edge;
        MoveToEx(canvas, near_edge, near_edge, nullptr);
        LineTo(canvas, far_edge, far_edge);
        MoveToEx(canvas, far_edge, near_edge, nullptr);
        LineTo(canvas, near_edge, far_edge);
        break;
    }
    case Face::circle: {
        const int inset = big * 28 / 100;
        Ellipse(canvas, inset, inset, big - inset, big - inset);
        break;
    }
    default: {
        Gdi letter(MakeFont(big * 0.68, FW_BOLD, L"Segoe UI"));
        SetBkMode(canvas, TRANSPARENT);
        Text(canvas, prompt.label, {0, -big / 20, big, big}, letter.font(), background, DT_CENTER);
        break;
    }
    }
    SelectObject(canvas, old_pen);
    SelectObject(canvas, old_brush);

    SetStretchBltMode(dc, HALFTONE);
    SetBrushOrgEx(dc, 0, 0, nullptr);
    StretchBlt(dc, x, center - size / 2, size, size, canvas, 0, 0, big, big, SRCCOPY);
    SelectObject(canvas, old_bitmap);
    DeleteDC(canvas);
    return size;
}

// Draws a button prompt and returns its width.
int Chip(const Panel& panel, HDC dc, const Prompt& prompt, int x, int center, COLORREF color,
         COLORREF backdrop = background) {
    if (prompt.face != Face::none) {
        return FaceButton(panel, dc, prompt, x, center, color, backdrop);
    }
    const HFONT font = panel.small.font();
    const int height = panel.S(22);
    const int width = std::max(height, TextWidth(dc, prompt.label, font) + panel.S(12));
    const RECT box{x, center - height / 2, x + width, center + height / 2};
    Gdi pen(CreatePen(PS_SOLID, std::max(1, panel.S(1.2)), color));
    const auto old_pen = SelectObject(dc, pen);
    const auto old_brush = SelectObject(dc, GetStockObject(NULL_BRUSH));
    RoundRect(dc, box.left, box.top, box.right, box.bottom, panel.S(6), panel.S(6));
    SelectObject(dc, old_brush);
    SelectObject(dc, old_pen);
    Text(dc, prompt.label, box, font, color, DT_CENTER);
    return width;
}

std::wstring Level(unsigned level) {
    return L"+" + std::to_wstring(level);
}

LRESULT CALLBACK PanelProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    auto* panel = reinterpret_cast<Panel*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        panel = static_cast<Panel*>(reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams);
        panel->window = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(panel));
    }
    if (!panel) {
        return DefWindowProcW(window, message, wparam, lparam);
    }
    switch (message) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
    case WM_PRINTCLIENT: {
        PAINTSTRUCT paint{};
        const HDC dc = message == WM_PAINT ? BeginPaint(window, &paint) : reinterpret_cast<HDC>(wparam);
        RECT client{};
        GetClientRect(window, &client);
        const HDC memory = CreateCompatibleDC(dc);
        Gdi bitmap(CreateCompatibleBitmap(dc, client.right, client.bottom));
        const auto old = SelectObject(memory, bitmap);
        SetBkMode(memory, TRANSPARENT);
        panel->Paint(memory, client);
        BitBlt(dc, 0, 0, client.right, client.bottom, memory, 0, 0, SRCCOPY);
        SelectObject(memory, old);
        DeleteDC(memory);
        if (message == WM_PAINT) {
            EndPaint(window, &paint);
        }
        return 0;
    }
    case WM_MOUSEACTIVATE:
        return panel->activates ? MA_ACTIVATE : MA_NOACTIVATE;
    case WM_SETCURSOR:
        SetCursor(LoadCursorW(nullptr, MAKEINTRESOURCEW(32512)));
        return TRUE;
    case WM_LBUTTONUP:
        panel->Click({GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)});
        return 0;
    case WM_KEYDOWN:
        if (panel->Key(wparam)) {
            return 0;
        }
        break;
    case WM_MOUSEWHEEL:
        panel->Wheel(GET_WHEEL_DELTA_WPARAM(wparam));
        return 0;
    case WM_TIMER:
        panel->Timer();
        return 0;
    case WM_CLOSE:
        DestroyWindow(window);
        return 0;
    case WM_NCDESTROY: {
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        const std::unique_ptr<Panel> owned(panel);
        panel->Destroyed();
        break;
    }
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

HWND Create(HINSTANCE instance, std::unique_ptr<Panel> panel, SIZE size) {
    WNDCLASSEXW type{sizeof type};
    if (!GetClassInfoExW(instance, panel_class, &type)) {
        type = {sizeof type};
        type.lpfnWndProc = PanelProc;
        type.hInstance = instance;
        type.lpszClassName = panel_class;
        type.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
        if (!RegisterClassExW(&type)) {
            return nullptr;
        }
    }
    const DWORD style = WS_EX_LAYERED | WS_EX_TOOLWINDOW | (panel->activates ? 0 : WS_EX_NOACTIVATE);
    const HWND owner = panel->owner;
    auto* raw = panel.release();
    const HWND window = CreateWindowExW(style, panel_class, L"Bulk Refine", WS_POPUP,
                                        0, 0, size.cx, size.cy, owner, nullptr, instance, raw);
    if (!window) {
        delete raw;
        return nullptr;
    }
    SetLayeredWindowAttributes(window, 0, opacity, LWA_ALPHA);
    return window;
}

template <typename T>
T* Get(HWND window) {
    if (!IsWindow(window)) {
        return nullptr;
    }
    return dynamic_cast<T*>(reinterpret_cast<Panel*>(GetWindowLongPtrW(window, GWLP_USERDATA)));
}

RECT OwnerScreenRect(HWND owner) {
    RECT client{};
    GetClientRect(owner, &client);
    POINT origin{};
    ClientToScreen(owner, &origin);
    OffsetRect(&client, origin.x, origin.y);
    return client;
}

void Center(HWND panel, HWND owner, double vertical) {
    const RECT area = OwnerScreenRect(owner);
    RECT own{};
    GetWindowRect(panel, &own);
    const int width = own.right - own.left;
    const int height = own.bottom - own.top;
    const int x = area.left + (area.right - area.left - width) / 2;
    const int y = area.top + static_cast<int>((area.bottom - area.top - height) * vertical);
    SetWindowPos(panel, HWND_TOP, x, y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
}

// ---- Preview -------------------------------------------------------------

constexpr double preview_width = 820;
constexpr double padding = 28;
constexpr double header_height = 86;
constexpr double columns_height = 30;
constexpr double footer_height = 70;
constexpr double row_height = 30;
constexpr double group_padding = 10;
constexpr double group_gap = 8;

struct PreviewPanel final : Panel {
    PreviewPanel(HWND owner_window, std::vector<Merge> list, Prompts shown, std::function<void(bool)> done)
        : Panel(owner_window), merges(std::move(list)), prompts(shown), on_close(std::move(done)) {
        activates = true;
        for (const auto& merge : merges) {
            content += GroupHeight(merge) + S(group_gap);
            inputs += merge.inputs.size();
        }
    }

    std::vector<Merge> merges;
    Prompts prompts;
    std::function<void(bool)> on_close;
    bool closed = false;
    int content = 0;
    int scroll = 0;
    std::size_t inputs = 0;
    RECT list{};
    RECT confirm{};
    RECT cancel{};

    int GroupHeight(const Merge& merge) const {
        return S(row_height) * static_cast<int>(merge.inputs.size()) + 2 * S(group_padding);
    }

    int Height() const {
        const RECT area = OwnerScreenRect(owner);
        const int chrome = S(padding) / 2 + S(header_height + columns_height + footer_height) + S(6);
        const int limit = std::max(chrome + S(row_height) * 3, static_cast<int>((area.bottom - area.top) * 0.78));
        return std::min(chrome + content, limit);
    }

    void Finish(bool approve) {
        if (closed) {
            return;
        }
        closed = true;
        const auto done = on_close;
        const HWND self = window;
        done(approve);
        DestroyWindow(self);
    }

    void Destroyed() override {
        if (!closed) {
            closed = true;
            on_close(false);
        }
    }

    void ScrollBy(int delta) {
        const int limit = std::max(0, content - static_cast<int>(list.bottom - list.top));
        const int next = std::clamp(scroll + delta, 0, limit);
        if (next != scroll) {
            scroll = next;
            InvalidateRect(window, nullptr, FALSE);
        }
    }

    bool Key(WPARAM key) override {
        switch (key) {
        case VK_RETURN:
        case VK_SPACE:
            Finish(true);
            return true;
        case VK_ESCAPE:
        case VK_BACK:
            Finish(false);
            return true;
        case VK_UP:
            ScrollBy(-S(row_height) * 2);
            return true;
        case VK_DOWN:
            ScrollBy(S(row_height) * 2);
            return true;
        case VK_PRIOR:
            ScrollBy(-(list.bottom - list.top) * 3 / 4);
            return true;
        case VK_NEXT:
            ScrollBy((list.bottom - list.top) * 3 / 4);
            return true;
        }
        return false;
    }

    void Wheel(int delta) override {
        ScrollBy(-delta * S(row_height) * 3 / WHEEL_DELTA);
    }

    void Click(POINT point) override {
        if (PtInRect(&confirm, point)) {
            Finish(true);
        } else if (PtInRect(&cancel, point)) {
            Finish(false);
        }
    }

    void PaintGroup(HDC dc, const Merge& merge, int top, int left, int right) const {
        const int height = GroupHeight(merge);
        Fill(dc, {left, top, right, top + height}, raised);
        const int inner = right - left;
        const int input_right = left + inner * 50 / 100;
        const int bracket = input_right + S(22);
        const int output_left = left + inner * 62 / 100;
        const int first = top + S(group_padding) + S(row_height) / 2;
        const int last = first + S(row_height) * (static_cast<int>(merge.inputs.size()) - 1);
        const int middle = (first + last) / 2;
        const int stroke = std::max(1, S(1.5));

        int y = top + S(group_padding);
        for (const auto& copy : merge.inputs) {
            const RECT row{left + S(16), y, input_right, y + S(row_height)};
            const int level_width = S(40);
            const int id_width = S(86);
            Text(dc, copy.name, {row.left, row.top, row.right - level_width - id_width, row.bottom},
                 body.font(), text, DT_LEFT | DT_END_ELLIPSIS);
            Text(dc, L"#" + std::to_wstring(copy.id),
                 {row.right - level_width - id_width, row.top, row.right - level_width - S(6), row.bottom},
                 small.font(), dim, DT_RIGHT);
            Text(dc, Level(copy.level), {row.right - level_width, row.top, row.right, row.bottom},
                 level.font(), gold, DT_RIGHT);
            const int center = y + S(row_height) / 2;
            Line(dc, input_right + S(8), center, bracket, center, edge, stroke);
            y += S(row_height);
        }
        Line(dc, bracket, first, bracket, last + 1, edge, stroke);
        const int arrow_tip = output_left - S(14);
        Line(dc, bracket, middle, arrow_tip, middle, gold, stroke);
        const POINT head[]{{arrow_tip + S(7), middle}, {arrow_tip - S(2), middle - S(6)},
                           {arrow_tip - S(2), middle + S(6)}};
        Gdi brush(CreateSolidBrush(gold));
        Gdi pen(CreatePen(PS_SOLID, 1, gold));
        const auto old_brush = SelectObject(dc, brush);
        const auto old_pen = SelectObject(dc, pen);
        Polygon(dc, head, 3);
        SelectObject(dc, old_pen);
        SelectObject(dc, old_brush);

        const RECT output{output_left, middle - S(row_height) / 2, right - S(16), middle + S(row_height) / 2};
        const int level_width = S(48);
        Text(dc, merge.output.name, {output.left, output.top, output.right - level_width, output.bottom},
             strong.font(), text, DT_LEFT | DT_END_ELLIPSIS);
        Text(dc, Level(merge.output.level), {output.right - level_width, output.top, output.right, output.bottom},
             title.font(), gold, DT_RIGHT);
    }

    void Paint(HDC dc, const RECT& client) override {
        Chrome(*this, dc, client);
        const int left = client.left + S(padding);
        const int right = client.right - S(padding);
        int y = client.top + S(padding) / 2;

        Text(dc, L"Bulk Refine", {left, y, right, y + S(44)}, title.font(), gold, DT_LEFT);
        const std::wstring count = std::to_wstring(inputs) + (inputs == 1 ? L" copy in" : L" copies in") +
            L"  ·  " + std::to_wstring(merges.size()) + (merges.size() == 1 ? L" item out" : L" items out");
        Text(dc, count, {left, y, right, y + S(44)}, body.font(), dim, DT_RIGHT);
        y += S(44);
        Text(dc, L"Same Equipment refinement. Each copy on the left is used up to make the item on its right.",
             {left, y, right, y + S(26)}, small.font(), dim, DT_LEFT | DT_END_ELLIPSIS);
        y = client.top + S(padding) / 2 + S(header_height);
        Line(dc, left, y, right, y, faint, 1);

        const int inner = right - left;
        Text(dc, L"IN  ·  CONSUMED", {left + S(16), y, right, y + S(columns_height)}, small.font(), dim, DT_LEFT);
        Text(dc, L"OUT  ·  REFINED", {left + inner * 62 / 100, y, right, y + S(columns_height)},
             small.font(), dim, DT_LEFT);
        y += S(columns_height);

        const int footer = client.bottom - S(footer_height);
        list = {left, y, right, footer - S(6)};
        const int saved = SaveDC(dc);
        IntersectClipRect(dc, list.left, list.top, list.right, list.bottom);
        const bool overflow = content > list.bottom - list.top;
        const int group_right = overflow ? right - S(12) : right;
        int top = list.top - scroll;
        for (const auto& merge : merges) {
            const int height = GroupHeight(merge);
            if (top + height >= list.top && top <= list.bottom) {
                PaintGroup(dc, merge, top, left, group_right);
            }
            top += height + S(group_gap);
        }
        RestoreDC(dc, saved);
        if (overflow) {
            const int track = list.bottom - list.top;
            const int thumb = std::max(S(24), track * track / content);
            const int range = std::max(1, content - track);
            const int offset = (track - thumb) * scroll / range;
            Fill(dc, {right - S(4), list.top, right, list.bottom}, faint);
            Fill(dc, {right - S(4), list.top + offset, right, list.top + offset + thumb}, edge);
        }

        Line(dc, left, footer, right, footer, faint, 1);
        const int center = footer + S(footer_height) / 2;
        Text(dc, L"Equipped, locked and customized gear is never used.",
             {left, center - S(14), right, center + S(14)}, small.font(), dim, DT_LEFT);

        const auto button = [&](const Prompt& prompt, const wchar_t* label, int button_right, bool primary) {
            const int label_width = TextWidth(dc, label, strong.font());
            const int width = S(14) + S(26) + S(8) + label_width + S(16);
            const RECT box{button_right - width, center - S(20), button_right, center + S(20)};
            if (primary) {
                Fill(dc, box, raised);
                Frame(dc, box, gold);
            } else {
                Frame(dc, box, edge);
            }
            const int chip = Chip(*this, dc, prompt, box.left + S(14), center, primary ? gold : dim,
                                  primary ? raised : background);
            Text(dc, label, {box.left + S(14) + chip + S(8), box.top, box.right, box.bottom},
                 strong.font(), primary ? text : dim, DT_LEFT);
            return box;
        };
        cancel = button(BackPrompt(prompts), L"Cancel", right, false);
        confirm = button(ConfirmPrompt(prompts), L"Refine all", cancel.left - S(12), true);
    }
};

// ---- Action button ------------------------------------------------------

struct ActionPanel final : Panel {
    ActionPanel(HWND owner_window, std::function<void()> clicked)
        : Panel(owner_window), on_click(std::move(clicked)) {}

    std::function<void()> on_click;
    Prompts prompts = Prompts::keyboard;

    void Click(POINT) override {
        const auto clicked = on_click;
        clicked();
    }

    void Paint(HDC dc, const RECT& client) override {
        Chrome(*this, dc, client);
        const int center = (client.top + client.bottom) / 2;
        int x = client.left + S(14);
        switch (prompts) {
        case Prompts::playstation:
        case Prompts::xbox: {
            const Prompt left{prompts == Prompts::playstation ? L"L3" : L"LS"};
            const Prompt right{prompts == Prompts::playstation ? L"R3" : L"RS"};
            x += Chip(*this, dc, left, x, center, gold) + S(4);
            x += Chip(*this, dc, right, x, center, gold);
            break;
        }
        default:
            x += Chip(*this, dc, {L"F8"}, x, center, gold);
        }
        Text(dc, L"Bulk Refine", {x + S(10), client.top, client.right - S(12), client.bottom},
             strong.font(), text, DT_LEFT);
    }
};

// ---- Progress -----------------------------------------------------------

struct ProgressPanel final : Panel {
    ProgressPanel(HWND owner_window, Prompts shown, std::function<void()> stop)
        : Panel(owner_window), prompts(shown), on_stop(std::move(stop)) {}

    Prompts prompts;
    std::function<void()> on_stop;
    std::wstring heading = L"Refining";
    std::wstring detail;
    double hold = 0;

    void Click(POINT) override {
        const auto stop = on_stop;
        stop();
    }

    void Paint(HDC dc, const RECT& client) override {
        Chrome(*this, dc, client);
        const int left = client.left + S(16);
        const int right = client.right - S(16);
        Text(dc, heading, {left, client.top + S(8), right, client.top + S(36)}, level.font(), gold, DT_LEFT);
        Text(dc, detail, {left, client.top + S(36), right, client.top + S(60)}, body.font(), text,
             DT_LEFT | DT_END_ELLIPSIS);
        const int center = client.top + S(78);
        const int chip = Chip(*this, dc, BackPrompt(prompts), left, center, dim);
        Text(dc, L"Hold to stop", {left + chip + S(8), center - S(12), right, center + S(12)},
             small.font(), dim, DT_LEFT);
        if (hold > 0) {
            const int width = static_cast<int>((client.right - client.left - 2) * std::min(hold, 1.0));
            Fill(dc, {client.left + 1, client.bottom - S(4), client.left + 1 + width, client.bottom - 1}, crimson);
        }
    }
};

// ---- Notice -------------------------------------------------------------

struct NoticePanel final : Panel {
    NoticePanel(HWND owner_window, std::wstring message) : Panel(owner_window), text_(std::move(message)) {}

    std::wstring text_;

    void Timer() override { DestroyWindow(window); }

    void Paint(HDC dc, const RECT& client) override {
        Chrome(*this, dc, client);
        Text(dc, text_, client, level.font(), text, DT_CENTER);
    }
};

} // namespace

HWND CreatePreview(HINSTANCE instance, HWND owner, std::vector<Merge> merges, Prompts prompts,
                   std::function<void(bool)> on_close) {
    auto panel = std::make_unique<PreviewPanel>(owner, std::move(merges), prompts, std::move(on_close));
    const SIZE size{panel->S(preview_width), panel->Height()};
    // A panel that never opened must not report an answer.
    panel->closed = true;
    const HWND window = Create(instance, std::move(panel), size);
    if (window) {
        Get<PreviewPanel>(window)->closed = false;
        Center(window, owner, 0.42);
    }
    return window;
}

void ClosePreview(HWND preview, bool approve) {
    if (auto* panel = Get<PreviewPanel>(preview)) {
        panel->Finish(approve);
    }
}

void ScrollPreview(HWND preview, int direction) {
    if (auto* panel = Get<PreviewPanel>(preview)) {
        panel->ScrollBy(direction * panel->S(row_height) * 2);
    }
}

HWND CreateActionButton(HINSTANCE instance, HWND owner, std::function<void()> on_click) {
    auto panel = std::make_unique<ActionPanel>(owner, std::move(on_click));
    const SIZE size{panel->S(230), panel->S(46)};
    return Create(instance, std::move(panel), size);
}

void SetActionPrompts(HWND button, Prompts prompts) {
    if (auto* panel = Get<ActionPanel>(button); panel && panel->prompts != prompts) {
        panel->prompts = prompts;
        InvalidateRect(button, nullptr, FALSE);
    }
}

HWND CreateProgress(HINSTANCE instance, HWND owner, Prompts prompts, std::function<void()> on_stop) {
    auto panel = std::make_unique<ProgressPanel>(owner, prompts, std::move(on_stop));
    const SIZE size{panel->S(400), panel->S(100)};
    return Create(instance, std::move(panel), size);
}

void SetProgress(HWND progress, std::wstring heading, std::wstring detail, double hold) {
    if (auto* panel = Get<ProgressPanel>(progress)) {
        if (panel->heading != heading || panel->detail != detail || std::abs(panel->hold - hold) > 0.01) {
            panel->heading = std::move(heading);
            panel->detail = std::move(detail);
            panel->hold = hold;
            InvalidateRect(progress, nullptr, FALSE);
        }
    }
}

HWND CreateNotice(HINSTANCE instance, HWND owner, std::wstring message, UINT milliseconds) {
    auto panel = std::make_unique<NoticePanel>(owner, std::move(message));
    const SIZE size{panel->S(440), panel->S(54)};
    const HWND window = Create(instance, std::move(panel), size);
    if (window) {
        Center(window, owner, 0.18);
        if (!SetTimer(window, 1, milliseconds, nullptr)) {
            PostMessageW(window, WM_CLOSE, 0, 0);
        }
    }
    return window;
}

void PlaceBottomLeft(HWND panel, HWND owner) {
    const RECT area = OwnerScreenRect(owner);
    RECT own{};
    GetWindowRect(panel, &own);
    const auto margin = static_cast<int>(std::lround(24 * ScaleFor(owner)));
    const int x = area.left + margin;
    const int y = area.bottom - (own.bottom - own.top) - margin;
    if (!IsWindowVisible(panel) || own.left != x || own.top != y) {
        SetWindowPos(panel, HWND_TOP, x, y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }
}

} // namespace bulk_refine::ui
