// Licensed under the MIT License
// How the control panel looks. Positions are in dialog units, so they grow with the text size of the display.

#include "PanelLook.h"
#include "PerformanceTest.h"
#include "resource.h"
#include <algorithm>

namespace
{
constexpr COLORREF c_Back = RGB(241, 243, 244), c_Page = RGB(255, 255, 255), c_Line = RGB(112, 122, 128), c_Bar = RGB(219, 222, 224);
constexpr COLORREF c_Header = RGB(200, 210, 215), c_Ink = RGB(38, 60, 74);
constexpr COLORREF c_Fine = RGB(226, 240, 228), c_FineLine = RGB(96, 150, 104), c_Problem = RGB(255, 190, 190), c_ProblemLine = RGB(205, 40, 40);

int         s_Tab = IDC_TAB_AUDIO;
MessageKind s_Message = MessageKind::Fine;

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

void Text(HDC dc, RECT r, const wchar_t * text, UINT align)
{
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, c_Ink);
    DrawTextW(dc, text, -1, &r, align | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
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
} // namespace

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

// Drawn off screen and copied in one go, so nothing flickers.
void PaintPanel(HWND window, HDC screen)
{
    RECT all;
    GetClientRect(window, &all);
    HDC       dc = CreateCompatibleDC(screen);
    HBITMAP   bitmap = CreateCompatibleBitmap(screen, all.right, all.bottom);
    const int saved = SaveDC(dc);
    SelectObject(dc, bitmap);
    SetDCBrushColor(dc, c_Back);
    FillRect(dc, &all, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    SelectObject(dc, reinterpret_cast<HFONT>(SendMessageW(window, WM_GETFONT, 0, 0)));

    RECT header = Place(window, c_HeaderPlace);
    Fill(dc, header, c_Header, c_Line);
    Text(dc, header, L"KOMPLETE AUDIO 6 \x2013 CONTROL PANEL", DT_CENTER);
    header.right -= (header.bottom - header.top) / 3;
    Text(dc, header, L"KompleteDriver", DT_RIGHT);

    Fill(dc, Place(window, c_PagePlace), c_Page, c_Line);
    for (const Box & box : c_Boxes)
    {
        if (box.Tab == s_Tab)
        {
            Fill(dc, Place(window, box.Place), c_Page, c_Line);
            const RECT title = Place(window, {box.Place.left + 5, box.Place.top + 4, box.Place.right - 5, box.Place.top + 15});
            SetDCBrushColor(dc, c_Bar);
            FillRect(dc, &title, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
            Text(dc, title, box.Title, DT_CENTER);
        }
    }

    for (int id : {IDC_STATE, IDC_DELAY_IN, IDC_DELAY_OUT, IDC_DELAY_BOTH, IDC_DEVICE_RATE, IDC_ERRORS, IDC_LOST, IDC_GAPS, IDC_LATE, IDC_WINDOWS_LATE, IDC_MIDI_IN, IDC_MIDI_OUT, IDC_MIDI_ERRORS, IDC_TEST_NOW, IDC_TEST_WORST, IDC_DRIVER, IDC_FIRMWARE})
    {
        if (TabOf(id) == s_Tab)
        {
            RECT value;
            GetWindowRect(GetDlgItem(window, id), &value);
            MapWindowPoints(nullptr, window, reinterpret_cast<POINT *>(&value), 2);
            InflateRect(&value, 2, 2);
            Fill(dc, value, c_Page, c_Bar);
        }
    }

    const bool problem = (s_Message == MessageKind::Problem);
    RECT       message = Place(window, c_MessagePlace);
    Fill(dc, message, problem ? c_Problem : c_Fine, problem ? c_ProblemLine : c_FineLine);
    message.right = Place(window, {0, 0, 108, 0}).right;
    Text(dc, message, problem ? L"!" : L"\x2713", DT_CENTER);
    BitBlt(screen, 0, 0, all.right, all.bottom, dc, 0, 0, SRCCOPY);
    RestoreDC(dc, saved);
    DeleteObject(bitmap);
    DeleteDC(dc);
}

void DrawTab(const DRAWITEMSTRUCT & item)
{
    const bool selected = (static_cast<int>(item.CtlID) == s_Tab);
    const int  saved = SaveDC(item.hDC);
    wchar_t    text[40];
    GetWindowTextW(item.hwndItem, text, ARRAYSIZE(text));
    RECT r = item.rcItem;
    SetDCBrushColor(item.hDC, c_Back);
    FillRect(item.hDC, &r, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    if (!selected) // the page's edge passes behind the closed tabs
    {
        const HWND window = GetParent(item.hwndItem);
        const int  edge = Place(window, c_PagePlace).left - Place(window, c_HeaderPlace).left;
        const RECT line{edge, r.top, edge + 1, r.bottom}, page{edge + 1, r.top, r.right, r.bottom};
        SetDCBrushColor(item.hDC, c_Line);
        FillRect(item.hDC, &line, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        SetDCBrushColor(item.hDC, c_Page);
        FillRect(item.hDC, &page, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    }
    r.right += selected ? 6 : -4; // the open tab runs into its page
    Fill(item.hDC, r, selected ? c_Page : c_Back, c_Line);
    r.left += (r.bottom - r.top) / 3;
    SelectObject(item.hDC, reinterpret_cast<HFONT>(SendMessageW(item.hwndItem, WM_GETFONT, 0, 0)));
    Text(item.hDC, r, text, DT_LEFT);
    if ((item.itemState & ODS_FOCUS) && !(item.itemState & ODS_NOFOCUSRECT))
    {
        RECT focus = item.rcItem;
        InflateRect(&focus, -4, -4);
        DrawFocusRect(item.hDC, &focus);
    }
    RestoreDC(item.hDC, saved);
}

// One bar for each result, green, amber or red. The lines are at 1 and 2 ms, the top is 3 ms.
void DrawGraph(const DRAWITEMSTRUCT & item)
{
    constexpr ULONG   top = 3000;
    const TestResults test = GetTestResults();
    const RECT        r = item.rcItem;
    const int         height = r.bottom - r.top, width = r.right - r.left;
    HDC               dc = CreateCompatibleDC(item.hDC);
    HBITMAP           bitmap = CreateCompatibleBitmap(item.hDC, width, height);
    const int         saved = SaveDC(dc);
    SelectObject(dc, bitmap);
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
    BitBlt(item.hDC, r.left, r.top, width, height, dc, 0, 0, SRCCOPY);
    RestoreDC(dc, saved);
    DeleteObject(bitmap);
    DeleteDC(dc);
}

HBRUSH ControlColour(HDC dc, HWND control)
{
    const COLORREF back = (GetDlgCtrlID(control) != IDC_STATUS) ? c_Page : (s_Message == MessageKind::Problem) ? c_Problem : c_Fine;
    SetTextColor(dc, c_Ink);
    SetBkColor(dc, back);
    SetDCBrushColor(dc, back);
    return static_cast<HBRUSH>(GetStockObject(DC_BRUSH));
}
