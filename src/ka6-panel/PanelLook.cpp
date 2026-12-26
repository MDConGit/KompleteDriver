// Licensed under the MIT License
// How the control panel looks. All text is drawn with GDI+, because Windows' controls squeeze and colour the letters. Positions are in dialog units, so they grow with the text size of the display.

#include "PanelLook.h"
#include "PerformanceTest.h"
#include "resource.h"
#include <algorithm>
#include <gdiplus.h>
#include <uxtheme.h>
#include <vssym32.h>

#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "uxtheme.lib")

namespace
{
constexpr COLORREF c_Back = RGB(241, 243, 244), c_Page = RGB(255, 255, 255), c_Line = RGB(112, 122, 128), c_Bar = RGB(219, 222, 224);
constexpr COLORREF c_Header = RGB(200, 210, 215), c_Ink = RGB(38, 60, 74);
constexpr COLORREF c_Off = RGB(160, 168, 173), c_Hot = RGB(226, 236, 242), c_ListLine = RGB(170, 178, 183);
constexpr COLORREF c_Fine = RGB(226, 240, 228), c_FineLine = RGB(96, 150, 104), c_Problem = RGB(255, 190, 190), c_ProblemLine = RGB(205, 40, 40);

constexpr wchar_t c_Titles[] = L"Segoe UI Semibold"; // a font of its own: bold Segoe UI is much heavier

int         s_Tab = IDC_TAB_AUDIO;
MessageKind s_Message = MessageKind::Fine;

ULONG_PTR   s_Gdiplus{};
HWND        s_HotList{}; // under the mouse

struct Box
{
    int             Tab;
    RECT            Place; // left, top, right, bottom
    const wchar_t * Title;
};
constexpr RECT c_HeaderPlace{8, 8, 462, 28}, c_PagePlace{73, 36, 462, 254}, c_MessagePlace{82, 230, 453, 248};
constexpr Box  c_Boxes[] = {
    {IDC_TAB_AUDIO, {82, 44, 263, 154}, L"Audio processing"},
    {IDC_TAB_AUDIO, {272, 44, 453, 154}, L"Device monitor"},
    {IDC_TAB_AUDIO, {82, 160, 263, 223}, L"Digital sync source"},
    {IDC_TAB_AUDIO, {272, 160, 453, 223}, L"Direct monitoring"},
    {IDC_TAB_WINDOWS, {82, 44, 453, 136}, L"Windows audio"},
    {IDC_TAB_DIAGNOSTICS, {82, 44, 263, 154}, L"Drop-out detection"},
    {IDC_TAB_DIAGNOSTICS, {272, 44, 453, 154}, L"Connection monitor"},
    {IDC_TAB_DIAGNOSTICS, {82, 160, 263, 223}, L"System performance test"},
    {IDC_TAB_DIAGNOSTICS, {272, 160, 453, 223}, L"Information"},
};

// Draws off screen and shows the result in one go, so that nothing flickers. Positions stay the same.
class Canvas
{
  public:
    Canvas(HDC screen, const RECT & area) : m_buffer(BeginBufferedPaint(screen, &area, BPBF_COMPATIBLEBITMAP, nullptr, &m_dc))
    {
        if (!m_buffer)
        {
            m_dc = screen;
        }
        m_saved = SaveDC(m_dc);
    }
    ~Canvas()
    {
        RestoreDC(m_dc, m_saved);
        if (m_buffer)
        {
            EndBufferedPaint(m_buffer, TRUE);
        }
    }
    Canvas(const Canvas &) = delete;
    Canvas & operator=(const Canvas &) = delete;
    operator HDC() const { return m_dc; }

  private:
    HDC          m_dc{};
    HPAINTBUFFER m_buffer{};
    int          m_saved{};
};

RECT Place(HWND window, RECT units)
{
    MapDialogRect(window, &units);
    return units;
}

void Fill(HDC dc, const RECT & r, COLORREF fill, COLORREF line)
{
    SelectObject(dc, GetStockObject(DC_BRUSH));
    SelectObject(dc, GetStockObject(DC_PEN));
    SetDCBrushColor(dc, fill);
    SetDCPenColor(dc, line);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, 4, 4);
}

// An & marks the key of a control and is left out.
void Text(HWND window, HDC dc, const RECT & r, const wchar_t * text, Gdiplus::StringAlignment align, COLORREF colour = c_Ink, const wchar_t * face = L"Segoe UI")
{
    wchar_t shown[300];
    int     length = 0;
    for (; *text && (length < ARRAYSIZE(shown) - 1); ++text)
    {
        if (*text != L'&')
        {
            shown[length++] = *text;
        }
    }
    shown[length] = 0;
    Gdiplus::Graphics graphics(dc);
    graphics.SetTextRenderingHint(Gdiplus::TextRenderingHintClearTypeGridFit);
    const Gdiplus::Font       font(face, 12.0f * GetDpiForWindow(window) / 96, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
    const Gdiplus::SolidBrush brush(Gdiplus::Color(GetRValue(colour), GetGValue(colour), GetBValue(colour)));
    Gdiplus::StringFormat     format(Gdiplus::StringFormat::GenericTypographic());
    format.SetFormatFlags(format.GetFormatFlags() | Gdiplus::StringFormatFlagsNoWrap | Gdiplus::StringFormatFlagsNoClip);
    format.SetAlignment(align);
    format.SetLineAlignment(Gdiplus::StringAlignmentCenter);
    const Gdiplus::RectF place(static_cast<float>(r.left), static_cast<float>(r.top), static_cast<float>(r.right - r.left), static_cast<float>(r.bottom - r.top));
    graphics.DrawString(shown, length, &font, place, &format, &brush);
}

void Paint(HDC dc, const RECT & r, COLORREF colour)
{
    SetDCBrushColor(dc, colour);
    FillRect(dc, &r, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
}

bool IsValue(int id)
{
    constexpr int values[] = {IDC_STATE, IDC_DELAY_IN, IDC_DELAY_OUT, IDC_DELAY_BOTH, IDC_DEVICE_RATE, IDC_ERRORS, IDC_LOST, IDC_GAPS, IDC_LATE, IDC_WINDOWS_LATE,
                              IDC_MIDI_IN, IDC_MIDI_OUT, IDC_MIDI_ERRORS, IDC_TEST_NOW, IDC_TEST_WORST, IDC_DRIVER, IDC_FIRMWARE};
    return std::find(std::begin(values), std::end(values), id) != std::end(values);
}

// The tab whose page a control is on, or 0 if it is always visible.
int TabOf(int id)
{
    switch (id)
    {
    case IDC_STATUS:
    case IDC_TAB_AUDIO:
    case IDC_TAB_WINDOWS:
    case IDC_TAB_DIAGNOSTICS:
        return 0;
    case IDC_WINDOWS:
    case IDC_LOWDELAY:
    case IDC_INPUT_RAW:
    case IDC_WINDOWS_NOTE:
    case IDC_LABEL_WINDOWS:
        return IDC_TAB_WINDOWS;
    case IDC_ERRORS:
    case IDC_LOST:
    case IDC_GAPS:
    case IDC_LATE:
    case IDC_WINDOWS_LATE:
    case IDC_MIDI_IN:
    case IDC_MIDI_OUT:
    case IDC_MIDI_ERRORS:
    case IDC_TEST_NOW:
    case IDC_TEST_WORST:
    case IDC_DRIVER:
    case IDC_FIRMWARE:
    case IDC_RESET:
    case IDC_TEST_START:
    case IDC_TEST_GRAPH:
    case IDC_PROJECT:
    case IDC_LABEL_DIAGNOSTICS:
        return IDC_TAB_DIAGNOSTICS;
    default:
        return IDC_TAB_AUDIO;
    }
}
LRESULT CALLBACK ListProc(HWND list, UINT message, WPARAM wParam, LPARAM lParam, UINT_PTR, DWORD_PTR);

// Everything draws its own background, so Windows need not wipe it first.
LRESULT CALLBACK NoEraseProc(HWND control, UINT message, WPARAM wParam, LPARAM lParam, UINT_PTR, DWORD_PTR)
{
    return (message == WM_ERASEBKGND) ? TRUE : DefSubclassProc(control, message, wParam, lParam);
}
} // namespace

void SetUpLists(HWND window)
{
    for (HWND control = GetWindow(window, GW_CHILD); control; control = GetWindow(control, GW_HWNDNEXT))
    {
        SetWindowSubclass(control, NoEraseProc, 2, 0);
    }
    const int height = Place(window, {0, 0, 0, 12}).bottom; // like the boxes with values
    for (int id : {IDC_RATE, IDC_BUFFER, IDC_USB, IDC_EARLY, IDC_FAST, IDC_WINDOWS})
    {
        const HWND list = GetDlgItem(window, id);
        SetWindowSubclass(list, ListProc, 1, 0); // once is enough, and again does no harm
        SendMessageW(list, CB_SETITEMHEIGHT, static_cast<WPARAM>(-1), height - 6); // Windows adds its border
        SendMessageW(list, CB_SETITEMHEIGHT, 0, height);
    }
}

void ShowPage(HWND window, int tab)
{
    s_Tab = tab;
    for (HWND control = GetWindow(window, GW_CHILD); control; control = GetWindow(control, GW_HWNDNEXT))
    {
        const int page = TabOf(GetDlgCtrlID(control));
        ShowWindow(control, ((page == 0) || (page == tab)) ? SW_SHOWNA : SW_HIDE);
    }
    RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
}

void SetMessageKind(HWND window, MessageKind kind)
{
    if (s_Message != kind)
    {
        s_Message = kind;
        const RECT place = Place(window, c_MessagePlace);
        RedrawWindow(window, &place, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
    }
}

void PaintPanel(HWND window, HDC screen)
{
    RECT all;
    GetClientRect(window, &all);
    const Canvas dc(screen, all);
    SetDCBrushColor(dc, c_Back);
    FillRect(dc, &all, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));

    RECT header = Place(window, c_HeaderPlace);
    Fill(dc, header, c_Header, c_Line);
    Text(window, dc, header, L"KOMPLETE AUDIO 6 \x2013 CONTROL PANEL", Gdiplus::StringAlignmentCenter, c_Ink, c_Titles);
    header.right -= (header.bottom - header.top) / 3;
    Text(window, dc, header, L"KompleteDriver", Gdiplus::StringAlignmentFar);

    Fill(dc, Place(window, c_PagePlace), c_Page, c_Line);
    for (const Box & box : c_Boxes)
    {
        if (box.Tab == s_Tab)
        {
            Fill(dc, Place(window, box.Place), c_Page, c_Line);
            const RECT title = Place(window, {box.Place.left + 5, box.Place.top + 4, box.Place.right - 5, box.Place.top + 15});
            SetDCBrushColor(dc, c_Bar);
            FillRect(dc, &title, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
            Text(window, dc, title, box.Title, Gdiplus::StringAlignmentCenter, c_Ink, c_Titles);
        }
    }

    const bool problem = (s_Message == MessageKind::Problem);
    RECT       message = Place(window, c_MessagePlace);
    Fill(dc, message, problem ? c_Problem : c_Fine, problem ? c_ProblemLine : c_FineLine);
    message.right = Place(window, {0, 0, 108, 0}).right;
    Text(window, dc, message, problem ? L"!" : L"\x2713", Gdiplus::StringAlignmentCenter);
}

namespace
{
void DrawTab(const DRAWITEMSTRUCT & item)
{
    const bool selected = (static_cast<int>(item.CtlID) == s_Tab);
    const Canvas dc(item.hDC, item.rcItem);
    wchar_t    text[40];
    GetWindowTextW(item.hwndItem, text, ARRAYSIZE(text));
    RECT r = item.rcItem;
    SetDCBrushColor(dc, c_Back);
    FillRect(dc, &r, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    if (!selected) // the page's edge passes behind the closed tabs
    {
        const HWND window = GetParent(item.hwndItem);
        const int  edge = Place(window, c_PagePlace).left - Place(window, c_HeaderPlace).left;
        const RECT line{edge, r.top, edge + 1, r.bottom}, page{edge + 1, r.top, r.right, r.bottom};
        SetDCBrushColor(dc, c_Line);
        FillRect(dc, &line, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        SetDCBrushColor(dc, c_Page);
        FillRect(dc, &page, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    }
    r.right += selected ? 6 : -4; // the open tab runs into its page
    Fill(dc, r, selected ? c_Page : c_Back, c_Line);
    r.left += (r.bottom - r.top) / 3;
    Text(item.hwndItem, dc, r, text, Gdiplus::StringAlignmentNear);
    if ((item.itemState & ODS_FOCUS) && !(item.itemState & ODS_NOFOCUSRECT))
    {
        RECT focus = item.rcItem;
        InflateRect(&focus, -4, -4);
        DrawFocusRect(dc, &focus);
    }
}

// One bar for each result, green, amber or red. The lines are at 1 and 2 ms, the top is 3 ms.
void DrawGraph(const DRAWITEMSTRUCT & item)
{
    constexpr ULONG   top = 3000;
    const TestResults test = GetTestResults();
    const RECT        r = item.rcItem;
    const int         height = r.bottom - r.top, width = r.right - r.left;
    const Canvas      dc(item.hDC, r);
    const HBRUSH brush = static_cast<HBRUSH>(GetStockObject(DC_BRUSH));
    const RECT   all{0, 0, width, height};
    SetDCBrushColor(dc, c_Page);
    FillRect(dc, &all, brush);
    Fill(dc, all, c_Page, c_Bar);
    for (int i = 0; i < test.Count; ++i)
    {
        const ULONG us = std::min(test.History[i], top);
        const RECT  bar{1 + i * (width - 2) / c_TestHistory, height - 1 - static_cast<int>(us * (height - 2) / top), 1 + (i + 1) * (width - 2) / c_TestHistory, height - 1};
        SetDCBrushColor(dc, (test.History[i] < 1000) ? RGB(92, 170, 104) : (test.History[i] < 2000) ? RGB(232, 170, 60) : c_ProblemLine);
        FillRect(dc, &bar, brush);
    }
    for (int i = 1; i < 3; ++i)
    {
        const int  y = height - 1 - i * (height - 2) / 3;
        const RECT line{1, y, width - 1, y + 1};
        SetDCBrushColor(dc, c_Bar);
        FillRect(dc, &line, brush);
    }
}

const wchar_t * ListText(HWND list, UINT line, wchar_t (&text)[100])
{
    text[0] = 0;
    if (SendMessageW(list, CB_GETLBTEXTLEN, line, 0) < ARRAYSIZE(text))
    {
        SendMessageW(list, CB_GETLBTEXT, line, reinterpret_cast<LPARAM>(text));
    }
    return text;
}

void DrawLabel(const DRAWITEMSTRUCT & item)
{
    const int id = static_cast<int>(item.CtlID);
    wchar_t   text[300];
    GetWindowTextW(item.hwndItem, text, ARRAYSIZE(text));
    const Canvas dc(item.hDC, item.rcItem);
    if (IsValue(id))
    {
        Paint(dc, item.rcItem, c_Page);
        Fill(dc, item.rcItem, c_Page, c_Bar);
        Text(item.hwndItem, dc, item.rcItem, text, Gdiplus::StringAlignmentCenter);
        return;
    }
    Paint(dc, item.rcItem, (id != IDC_STATUS) ? c_Page : (s_Message == MessageKind::Problem) ? c_Problem : c_Fine);
    Text(item.hwndItem, dc, item.rcItem, text, Gdiplus::StringAlignmentNear);
}

// Only the lines of an open list. The closed box is drawn by PaintList.
void DrawListItem(const DRAWITEMSTRUCT & item)
{
    if ((item.itemState & ODS_COMBOBOXEDIT) || (item.itemID == static_cast<UINT>(-1)))
    {
        InvalidateRect(item.hwndItem, nullptr, FALSE);
        return;
    }
    wchar_t text[100];
    const Canvas dc(item.hDC, item.rcItem);
    Paint(dc, item.rcItem, (item.itemState & ODS_SELECTED) ? c_Hot : c_Page);
    Text(item.hwndItem, dc, item.rcItem, ListText(item.hwndItem, item.itemID, text), Gdiplus::StringAlignmentCenter);
}

// Asks where the mouse is, because an open list keeps the box from noticing it.
bool IsUnderMouse(HWND list)
{
    POINT mouse;
    if (!GetCursorPos(&mouse) || (WindowFromPoint(mouse) != list))
    {
        return false;
    }
    if (s_HotList != list)
    {
        s_HotList = list;
        TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, list, 0};
        TrackMouseEvent(&track);
    }
    return true;
}

// A flat box with the chosen line in the middle and a small arrow.
void PaintList(HWND list)
{
    PAINTSTRUCT paint;
    HDC         screen = BeginPaint(list, &paint);
    RECT        all;
    GetClientRect(list, &all);
    const bool enabled = IsWindowEnabled(list) != FALSE;
    const bool open = SendMessageW(list, CB_GETDROPPEDSTATE, 0, 0) != 0;
    const bool hot = enabled && (IsUnderMouse(list) || open);
    const bool active = enabled && (hot || (GetFocus() == list));
    {
        const Canvas dc(screen, all);
        Paint(dc, all, c_Page);
        Fill(dc, all, !enabled ? c_Back : hot ? c_Hot : c_Page, active ? c_Line : c_ListLine);

        wchar_t   text[100];
        const int chosen = static_cast<int>(SendMessageW(list, CB_GETCURSEL, 0, 0));
        const int size = MulDiv(4, GetDpiForWindow(list), 96), x = all.right - 3 * size, y = (all.bottom - size) / 2;
        RECT      place = all;
        place.right = x - size;
        place.left = all.right - place.right; // so that the text is in the middle of the box
        if (chosen >= 0)
        {
            Text(list, dc, place, ListText(list, chosen, text), Gdiplus::StringAlignmentCenter, enabled ? c_Ink : c_Off);
        }
        {
            Gdiplus::Graphics graphics(dc);
            graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
            const COLORREF            colour = enabled ? c_Ink : c_Off;
            const Gdiplus::SolidBrush brush(Gdiplus::Color(GetRValue(colour), GetGValue(colour), GetBValue(colour)));
            const Gdiplus::Point      arrow[] = {{x - size, y}, {x + size, y}, {x, y + size}};
            graphics.FillPolygon(&brush, arrow, 3);
        }
    }
    EndPaint(list, &paint);
}

LRESULT CALLBACK ListProc(HWND list, UINT message, WPARAM wParam, LPARAM lParam, UINT_PTR, DWORD_PTR)
{
    switch (message)
    {
    case WM_PAINT:
        PaintList(list);
        return 0;
    case WM_ERASEBKGND:
        return TRUE;
    case WM_MOUSEMOVE:
        if (s_HotList != list)
        {
            InvalidateRect(list, nullptr, FALSE);
        }
        if ((wParam & MK_LBUTTON) || SendMessageW(list, CB_GETDROPPEDSTATE, 0, 0))
        {
            break;
        }
        return 0; // Windows would draw its own highlight first
    case WM_MOUSELEAVE:
        s_HotList = nullptr;
        InvalidateRect(list, nullptr, FALSE);
        return 0;
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
    case WM_ENABLE:
    case CB_SETCURSEL:
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
    {
        // Windows draws by itself here, so not until it is done.
        const bool visible = IsWindowVisible(list) != FALSE;
        if (visible)
        {
            DefSubclassProc(list, WM_SETREDRAW, FALSE, 0);
        }
        const LRESULT result = DefSubclassProc(list, message, wParam, lParam);
        if (visible)
        {
            DefSubclassProc(list, WM_SETREDRAW, TRUE, 0);
        }
        InvalidateRect(list, nullptr, FALSE);
        return result;
    }
    }
    return DefSubclassProc(list, message, wParam, lParam);
}
} // namespace

void DrawControl(const DRAWITEMSTRUCT & item)
{
    if (item.CtlType == ODT_COMBOBOX)
    {
        DrawListItem(item);
    }
    else if (item.CtlID == IDC_TEST_GRAPH)
    {
        DrawGraph(item);
    }
    else if (item.CtlType == ODT_BUTTON)
    {
        DrawTab(item);
    }
    else
    {
        DrawLabel(item);
    }
}

LRESULT DrawButton(const NMCUSTOMDRAW & draw)
{
    const HWND  button = draw.hdr.hwndFrom;
    const DWORD type = GetWindowLongW(button, GWL_STYLE) & BS_TYPEMASK;
    if ((draw.dwDrawStage != CDDS_PREPAINT) || (type == BS_OWNERDRAW))
    {
        return CDRF_DODEFAULT;
    }
    const bool push = (type == BS_PUSHBUTTON) || (type == BS_DEFPUSHBUTTON), radio = (type == BS_AUTORADIOBUTTON);
    const bool disabled = (draw.uItemState & CDIS_DISABLED) != 0;
    // The states of all three parts are in this order: normal, hot, pressed, disabled.
    int state = disabled ? 4 : (draw.uItemState & CDIS_SELECTED) ? 3 : (draw.uItemState & CDIS_HOT) ? 2 : 1;
    if (!push && (SendMessageW(button, BM_GETCHECK, 0, 0) == BST_CHECKED))
    {
        state += 4;
    }
    wchar_t text[100];
    GetWindowTextW(button, text, ARRAYSIZE(text));
    RECT   r = draw.rc;
    const Canvas dc(draw.hdc, draw.rc);
    HTHEME theme = OpenThemeData(button, L"Button");
    Paint(dc, r, c_Page);
    if (push)
    {
        DrawThemeBackground(theme, dc, BP_PUSHBUTTON, state, &r, nullptr);
        Text(button, dc, r, text, Gdiplus::StringAlignmentCenter, disabled ? c_Off : c_Ink);
    }
    else
    {
        const int part = radio ? BP_RADIOBUTTON : BP_CHECKBOX;
        SIZE      size{13, 13};
        GetThemePartSize(theme, dc, part, state, nullptr, TS_DRAW, &size);
        const int  top = (r.top + r.bottom - size.cy) / 2;
        const RECT box{r.left, top, r.left + size.cx, top + size.cy};
        DrawThemeBackground(theme, dc, part, state, &box, nullptr);
        r.left = box.right + size.cx / 3;
        Text(button, dc, r, text, Gdiplus::StringAlignmentNear, disabled ? c_Off : c_Ink);
    }
    CloseThemeData(theme);
    if ((draw.uItemState & CDIS_FOCUS) && !(SendMessageW(button, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS))
    {
        InflateRect(&r, push ? -4 : 0, push ? -4 : 0);
        DrawFocusRect(dc, &r);
    }
    return CDRF_SKIPDEFAULT;
}

bool StartLook()
{
    Gdiplus::GdiplusStartupInput input;
    BufferedPaintInit();
    return Gdiplus::GdiplusStartup(&s_Gdiplus, &input, nullptr) == Gdiplus::Ok;
}

void StopLook()
{
    Gdiplus::GdiplusShutdown(s_Gdiplus);
    BufferedPaintUnInit();
}
