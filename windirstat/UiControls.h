// WinDirStat - Windows Directory Statistics
// Copyright © WinDirStat Team
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Distributed WITHOUT ANY WARRANTY; see LICENSE.md for details.

#pragma once

#include "UiWindow.h"

// -----------------------------------------------------------------------------
//  Standard controls
// -----------------------------------------------------------------------------
class CStatic : public CWnd
{
public:
    bool Create(const LPCWSTR lpszText, const DWORD dwStyle, const RECT& rect, CWnd* pParentWnd, const UINT nID = 0xFFFF)
    {
        return CreateEx(0, WC_STATICW, lpszText, dwStyle, rect, pParentWnd, nID);
    }
    HICON   SetIcon(HICON hIcon) { return reinterpret_cast<HICON>(SendNativeMessage(STM_SETICON, reinterpret_cast<WPARAM>(hIcon))); }
};

class CButton : public MessageTarget<CButton, CWnd>
{
public:
    bool Create(const LPCWSTR lpszCaption, const DWORD dwStyle, const RECT& rect, CWnd* pParentWnd, const UINT nID)
    {
        return CreateEx(0, WC_BUTTONW, lpszCaption, dwStyle, rect, pParentWnd, nID);
    }
    HICON SetIcon(HICON hIcon) { return reinterpret_cast<HICON>(SendNativeMessage(BM_SETIMAGE, IMAGE_ICON, hIcon)); }
    // Offset in 96-DPI units, also scaled with the application font size.
    void SetTextOffset(const CPoint& offset);
    static std::span<const RouteEntry> Routes();

private:
    bool OnCustomDraw(UINT id, NMHDR* header, LRESULT* result);
    CPoint m_textOffset;
    HDC m_textDrawDc = nullptr;
    CPoint m_textDrawOrigin;
};

class CEdit : public CWnd
{
public:
    bool Create(const DWORD dwStyle, const RECT& rect, CWnd* pParentWnd, const UINT nID)
    {
        return CreateEx(0, WC_EDITW, nullptr, dwStyle, rect, pParentWnd, nID);
    }
    void SetSel(const int start, const int end) { SendNativeMessage(EM_SETSEL, static_cast<WPARAM>(start), static_cast<LPARAM>(end)); }
    std::pair<int, int> GetSel() const { const DWORD selection = static_cast<DWORD>(SendNativeMessage(EM_GETSEL)); return { LOWORD(selection), HIWORD(selection) }; }
};

class CComboBox : public CWnd
{
public:
    bool Create(const DWORD dwStyle, const RECT& rect, CWnd* pParentWnd, const UINT nID)
    {
        return CreateEx(0, WC_COMBOBOXW, nullptr, dwStyle, rect, pParentWnd, nID);
    }
    int  AddString(LPCWSTR psz) { return static_cast<int>(SendNativeMessage(CB_ADDSTRING, 0, psz)); }
    int  AddString(const std::wstring& s) { return AddString(s.c_str()); }
    int  DeleteString(const UINT i) { return static_cast<int>(SendNativeMessage(CB_DELETESTRING, static_cast<WPARAM>(i))); }
    int  GetCount() const { return static_cast<int>(SendNativeMessage(CB_GETCOUNT)); }
    int  GetCurSel() const { return static_cast<int>(SendNativeMessage(CB_GETCURSEL)); }
    int  SetCurSel(const int i) { return static_cast<int>(SendNativeMessage(CB_SETCURSEL, static_cast<WPARAM>(i))); }
    DWORD_PTR GetItemData(const int i) const { return static_cast<DWORD_PTR>(SendNativeMessage(CB_GETITEMDATA, static_cast<WPARAM>(i))); }
    int  SetItemData(const int i, const DWORD_PTR data) { return static_cast<int>(SendNativeMessage(CB_SETITEMDATA, static_cast<WPARAM>(i), static_cast<LPARAM>(data))); }
    bool GetDroppedState() const { return static_cast<bool>(SendNativeMessage(CB_GETDROPPEDSTATE)); }
    std::wstring GetItemText(const int i) const
    {
        const int length = static_cast<int>(SendNativeMessage(CB_GETLBTEXTLEN, static_cast<WPARAM>(i)));
        if (length == CB_ERR) return {};
        std::wstring text(static_cast<std::size_t>(length) + 1, L'\0');
        const int copied = static_cast<int>(SendNativeMessage(CB_GETLBTEXT, static_cast<WPARAM>(i), text.data()));
        text.resize(static_cast<std::size_t>(std::max(copied, 0)));
        return text;
    }
};

class CListBox final : public CWnd
{
public:
    int  AddString(LPCWSTR psz) { return static_cast<int>(SendNativeMessage(LB_ADDSTRING, 0, psz)); }
    int  AddString(const std::wstring& s) { return AddString(s.c_str()); }
    int  InsertString(const int i, LPCWSTR psz) { return static_cast<int>(SendNativeMessage(LB_INSERTSTRING, static_cast<WPARAM>(i), psz)); }
    int  InsertString(const int i, const std::wstring& s) { return InsertString(i, s.c_str()); }
    int  DeleteString(const UINT i) { return static_cast<int>(SendNativeMessage(LB_DELETESTRING, static_cast<WPARAM>(i))); }
    int  GetCurSel() const { return static_cast<int>(SendNativeMessage(LB_GETCURSEL)); }
    int  SetCurSel(const int i) { return static_cast<int>(SendNativeMessage(LB_SETCURSEL, static_cast<WPARAM>(i))); }
};

class CProgressCtrl : public CWnd
{
public:
    bool Create(const DWORD dwStyle, const RECT& rect, CWnd* pParent, const UINT nID)
    {
        return CreateEx(0, PROGRESS_CLASSW, nullptr, dwStyle, rect, pParent, nID);
    }
    int  SetPos(const int n) { return static_cast<int>(SendNativeMessage(PBM_SETPOS, static_cast<WPARAM>(n))); }
    int  GetPos() const { return static_cast<int>(SendNativeMessage(PBM_GETPOS)); }
    std::pair<int, int> GetRange() const { PBRANGE range{}; SendNativeMessage(PBM_GETRANGE, true, &range); return { range.iLow, range.iHigh }; }
    void SetRange(const int nMin, const int nMax) { SendNativeMessage(PBM_SETRANGE32, static_cast<WPARAM>(nMin), static_cast<LPARAM>(nMax)); }
    COLORREF SetBkColor(const COLORREF c) { return static_cast<COLORREF>(SendNativeMessage(PBM_SETBKCOLOR, 0, static_cast<LPARAM>(c))); }
    void SetMarquee(const bool on, const int ms) { SendNativeMessage(PBM_SETMARQUEE, static_cast<WPARAM>(on), static_cast<LPARAM>(ms)); }
};

class CSliderCtrl final : public MessageTarget<CSliderCtrl, CWnd>
{
public:
    void SetRange(const int nMin, const int nMax, const bool bRedraw = false) { SendNativeMessage(TBM_SETRANGE, static_cast<WPARAM>(bRedraw), MAKELPARAM(nMin, nMax)); }
    int  GetPos() const { return static_cast<int>(SendNativeMessage(TBM_GETPOS)); }
    void SetPos(const int n) { SendNativeMessage(TBM_SETPOS, true, static_cast<LPARAM>(n)); }
    void SetPageSize(const int n) { SendNativeMessage(TBM_SETPAGESIZE, 0, static_cast<LPARAM>(n)); }
    static std::span<const RouteEntry> Routes();

private:
    bool OnCustomDraw(UINT id, NMHDR* header, LRESULT* result);
};

class CRichEditCtrl final : public CWnd
{
public:
    bool Create(const DWORD dwStyle, const RECT& rect, CWnd* pParentWnd, const UINT nID)
    {
        static const HMODULE richEdit = LoadLibraryW(L"Msftedit.dll");
        if (richEdit == nullptr) return false;
        return CreateEx(0, MSFTEDIT_CLASS, nullptr, dwStyle, rect, pParentWnd, nID);
    }
    DWORD SetEventMask(const DWORD mask) { return static_cast<DWORD>(SendNativeMessage(EM_SETEVENTMASK, 0, static_cast<LPARAM>(mask))); }
    void  SetSel(const long s, const long e)
    {
        CHARRANGE cr{ s, e }; SendNativeMessage(EM_EXSETSEL, 0, &cr);
    }
    void  SetBackgroundColor(const COLORREF color) { SendNativeMessage(EM_SETBKGNDCOLOR, false, static_cast<LPARAM>(color)); }
    void  EnableAutoUrlDetection() { SendNativeMessage(EM_AUTOURLDETECT, true); }
    DWORD SetOptions(const WORD op, const DWORD mask) { return static_cast<DWORD>(SendNativeMessage(EM_SETOPTIONS, op, static_cast<LPARAM>(mask))); }
    void  HideSelection() { SendNativeMessage(EM_HIDESELECTION, true, false); }
    bool  SetDefaultCharFormat(CHARFORMAT2W& cf) { return static_cast<bool>(SendNativeMessage(EM_SETCHARFORMAT, SCF_DEFAULT, &cf)); }
    std::wstring GetTextRange(const long cpMin, const long cpMax) const
    {
        std::wstring text(static_cast<std::size_t>(std::max(0L, cpMax - cpMin)) + 1, L'\0');
        TEXTRANGEW range{ .chrg = { cpMin, cpMax }, .lpstrText = text.data() };
        const long copied = static_cast<long>(SendNativeMessage(EM_GETTEXTRANGE, 0, &range));
        text.resize(static_cast<std::size_t>(std::max(0L, copied)));
        return text;
    }
};

class CToolTipCtrl final : public CWnd
{
public:
    bool Create(CWnd* pParentWnd);
    bool AddTool(WindowRef window, const LPCWSTR lpszText)
    {
        if (window == nullptr) return false;
        TTTOOLINFOW ti{}; ti.cbSize = sizeof(ti);
        ti.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
        ti.hwnd = window.Handle();
        ti.uId = reinterpret_cast<UINT_PTR>(window.Handle());
        ti.lpszText = const_cast<LPWSTR>(lpszText);
        return static_cast<bool>(SendNativeMessage(TTM_ADDTOOLW, 0, &ti));
    }
    bool AddTool(WindowRef window, const std::wstring& text) { return AddTool(window, text.c_str()); }
    bool AddTool(WindowRef window, const UINT_PTR id, const RECT& rect, const LPCWSTR lpszText)
    {
        if (window == nullptr) return false;
        TTTOOLINFOW ti{}; ti.cbSize = sizeof(ti);
        ti.uFlags = TTF_SUBCLASS;
        ti.hwnd = window.Handle();
        ti.uId = id;
        ti.rect = rect;
        ti.lpszText = const_cast<LPWSTR>(lpszText);
        return static_cast<bool>(SendNativeMessage(TTM_ADDTOOLW, 0, &ti));
    }
    void UpdateTipText(WindowRef window, const std::wstring& text)
    {
        if (window == nullptr) return;
        TTTOOLINFOW ti{}; ti.cbSize = sizeof(ti);
        ti.uFlags = TTF_IDISHWND;
        ti.hwnd = window.Handle();
        ti.uId = reinterpret_cast<UINT_PTR>(window.Handle());
        ti.lpszText = const_cast<LPWSTR>(text.c_str());
        SendNativeMessage(TTM_UPDATETIPTEXTW, 0, &ti);
    }
    void Activate() { SendNativeMessage(TTM_ACTIVATE, true); }
    void Pop() { SendNativeMessage(TTM_POP); }
    void SetToolRect(WindowRef window, const UINT_PTR id, const RECT& rect)
    {
        if (window == nullptr) return;
        TTTOOLINFOW ti{}; ti.cbSize = sizeof(ti);
        ti.hwnd = window.Handle();
        ti.uId = id;
        ti.rect = rect;
        SendNativeMessage(TTM_NEWTOOLRECTW, 0, &ti);
    }
    void SetMaxTipWidth(const int w) { SendNativeMessage(TTM_SETMAXTIPWIDTH, 0, static_cast<LPARAM>(w)); }
    void RelayEvent(MSG* pMsg) { SendNativeMessage(TTM_RELAYEVENT, 0, pMsg); }
};

class CHeaderCtrl final : public WindowRef
{
public:
    using WindowRef::WindowRef;
    int  GetItemCount() const { return static_cast<int>(SendMessage(HDM_GETITEMCOUNT)); }
    bool GetItem(const int i, HDITEMW* p) const { return static_cast<bool>(SendMessage(HDM_GETITEMW, static_cast<WPARAM>(i), p)); }
    bool SetItem(const int i, const HDITEMW* p) noexcept { return static_cast<bool>(SendMessage(HDM_SETITEMW, static_cast<WPARAM>(i), p)); }
};

struct RowDragSelect
{
    int anchor = -1;
    int current = -1;
    bool active = false;      // True once the pointer moves to a different row
    bool additive = false;    // True when preserving selection outside [anchor, current]
    bool invert = false;      // True when inverting each swept row's pre-drag state
    bool scrollTimer = false;

    bool IsTracking() const { return anchor >= 0; }

    void Begin(const int anchorRow, const int currentRow, const bool additiveMode, const bool invertMode)
    {
        anchor = anchorRow;
        current = currentRow;
        active = false;
        additive = additiveMode;
        invert = invertMode;
    }

    void Reset()
    {
        anchor = -1;
        current = -1;
        active = false;
    }

    bool Update(const int newRow)
    {
        if (anchor < 0 || newRow < 0 || newRow == current) return false;
        active = true;
        current = newRow;
        return true;
    }

    // Updates the swept range to newRow and invokes onSpan(first, last, entered) for changed spans.
    template <typename OnSpan>
    bool Update(const int newRow, OnSpan&& onSpan)
    {
        if (anchor < 0 || newRow < 0 || newRow == current) return false;

        const auto [oldFirst, oldLast] = std::minmax({ anchor, current });
        const auto [newFirst, newLast] = std::minmax({ anchor, newRow });

        active = true;
        current = newRow;

        if (oldFirst < newFirst) onSpan(oldFirst, std::min(oldLast, newFirst - 1), false);
        if (oldLast > newLast) onSpan(std::max(oldFirst, newLast + 1), oldLast, false);
        if (newFirst < oldFirst) onSpan(newFirst, std::min(newLast, oldFirst - 1), true);
        if (newLast > oldLast) onSpan(std::max(newFirst, oldLast + 1), newLast, true);
        return true;
    }

    void SyncScrollTimer(const HWND hwnd, const UINT_PTR timerId, const int delta)
    {
        if (hwnd == nullptr) return;
        if (delta != 0 && !scrollTimer)
        {
            ::SetTimer(hwnd, timerId, 50, nullptr);
            scrollTimer = true;
        }
        else if (delta == 0 && scrollTimer)
        {
            ::KillTimer(hwnd, timerId);
            scrollTimer = false;
        }
    }

    void StopScrollTimer(const HWND hwnd, const UINT_PTR timerId)
    {
        if (!scrollTimer) return;
        if (hwnd != nullptr) ::KillTimer(hwnd, timerId);
        scrollTimer = false;
    }

    static int AutoScrollDelta(const int y, const int top, const int bottom, const int rowHeight)
    {
        const int step = std::max(rowHeight, 1);
        if (y < top) return -std::clamp((top - y) / step + 1, 1, 5);
        if (y >= bottom) return std::clamp((y - bottom) / step + 1, 1, 5);
        return 0;
    }
};

class CListCtrl : public MessageTarget<CListCtrl, CWnd>
{
public:
    void SetStretchColumn(int column, int minWidth = 0, int snapThreshold = 0);
    void FitStretchColumn();
    void SetColumnWidthKeepSnap(int column, int width, bool refit = true);
    bool IsStretchSnapped() const { return m_stretchColumn >= 0 && m_snapped; }
    bool IsDragSelecting() const { return m_dragSelect.IsTracking(); }
    bool BeginDragSelect(int row, UINT nFlags, bool toggleMode = false);
    void EndDragSelect();
    static std::span<const RouteEntry> Routes();

    bool Create(const DWORD dwStyle, const RECT& rect, CWnd* pParent, const UINT nID)
    {
        return CreateEx(0, WC_LISTVIEWW, nullptr, dwStyle, rect, pParent, nID);
    }

    int  GetItemCount() const { return static_cast<int>(SendNativeMessage(LVM_GETITEMCOUNT)); }

    UINT GetItemState(const int i, const UINT mask) const { return static_cast<UINT>(SendNativeMessage(LVM_GETITEMSTATE, static_cast<WPARAM>(i), (LPARAM)mask)); }
    bool SetItemState(const int i, const UINT state, const UINT mask)
    {
        LVITEMW it{}; it.state = state; it.stateMask = mask; return static_cast<bool>(SendNativeMessage(LVM_SETITEMSTATE, static_cast<WPARAM>(i), &it));
    }
    int  GetNextItem(const int i, const int flags) const { return static_cast<int>(SendNativeMessage(LVM_GETNEXTITEM, static_cast<WPARAM>(i), (LPARAM)flags)); }
    int  GetSelectionMark() const { return static_cast<int>(SendNativeMessage(LVM_GETSELECTIONMARK)); }
    int  SetSelectionMark(const int i) { return static_cast<int>(SendNativeMessage(LVM_SETSELECTIONMARK, 0, (LPARAM)i)); }
    UINT GetSelectedCount() const { return static_cast<UINT>(SendNativeMessage(LVM_GETSELECTEDCOUNT)); }
    int  GetTopIndex() const { return static_cast<int>(SendNativeMessage(LVM_GETTOPINDEX)); }
    int  GetCountPerPage() const { return static_cast<int>(SendNativeMessage(LVM_GETCOUNTPERPAGE)); }
    bool EnsureVisible(const int i, const bool partial) { return static_cast<bool>(SendNativeMessage(LVM_ENSUREVISIBLE, static_cast<WPARAM>(i), (LPARAM)partial)); }
    bool GetItemRect(const int i, RECT& r, const UINT code = LVIR_BOUNDS) const
    {
        r.left = static_cast<LONG>(code);
        return static_cast<bool>(SendNativeMessage(LVM_GETITEMRECT, static_cast<WPARAM>(i), &r));
    }
    bool GetSubItemRect(const int i, const int sub, RECT& r) const
    {
        // Request the label rectangle using the native subitem convention.
        r.left = LVIR_LABEL;
        r.top = sub;
        return static_cast<bool>(SendNativeMessage(LVM_GETSUBITEMRECT, static_cast<WPARAM>(i), &r));
    }
    int  HitTest(const CPoint& pt, UINT* pFlags = nullptr) const { LVHITTESTINFO h{}; h.pt = pt; const int r = static_cast<int>(SendNativeMessage(LVM_HITTEST, 0, &h)); if (pFlags) *pFlags = h.flags; return r; }
    void RedrawItems(const int first, const int last) { SendNativeMessage(LVM_REDRAWITEMS, static_cast<WPARAM>(first), (LPARAM)last); }
    bool Scroll(const CSize& size) { return static_cast<bool>(SendNativeMessage(LVM_SCROLL, static_cast<WPARAM>(size.cx), (LPARAM)size.cy)); }
    DWORD SetExtendedStyle(const DWORD ex) { return static_cast<DWORD>(SendNativeMessage(LVM_SETEXTENDEDLISTVIEWSTYLE, 0, (LPARAM)ex)); }
    DWORD GetExtendedStyle() const { return static_cast<DWORD>(SendNativeMessage(LVM_GETEXTENDEDLISTVIEWSTYLE)); }
    bool SetBkColor(const COLORREF color) { return static_cast<bool>(SendNativeMessage(LVM_SETBKCOLOR, 0, static_cast<LPARAM>(color))); }
    bool SetTextBkColor(const COLORREF color) { return static_cast<bool>(SendNativeMessage(LVM_SETTEXTBKCOLOR, 0, static_cast<LPARAM>(color))); }
    bool SetTextColor(const COLORREF color) { return static_cast<bool>(SendNativeMessage(LVM_SETTEXTCOLOR, 0, static_cast<LPARAM>(color))); }
    bool SetItemCountEx(const int n, const DWORD flags = LVSICF_NOINVALIDATEALL) { return static_cast<bool>(SendNativeMessage(LVM_SETITEMCOUNT, static_cast<WPARAM>(n), (LPARAM)flags)); }
    void SetRowHeight(const int height)
    {
        const HIMAGELIST images = ImageList_Create(1, height, ILC_COLOR, 1, 1);
        SendNativeMessage(LVM_SETIMAGELIST, LVSIL_SMALL, images);
        SendNativeMessage(LVM_SETIMAGELIST, LVSIL_SMALL);
        if (images != nullptr) ImageList_Destroy(images);
    }

    int  InsertColumn(const int nCol, const LPCWSTR psz, const int fmt = LVCFMT_LEFT, const int width = -1, const int sub = -1)
    {
        LVCOLUMNW c{}; c.mask = LVCF_TEXT | LVCF_FMT; c.pszText = const_cast<LPWSTR>(psz); c.fmt = fmt;
        if (width != -1) { c.mask |= LVCF_WIDTH; c.cx = width; }
        if (sub != -1) { c.mask |= LVCF_SUBITEM; c.iSubItem = sub; }
        return static_cast<int>(SendNativeMessage(LVM_INSERTCOLUMNW, static_cast<WPARAM>(nCol), &c));
    }
    int  InsertColumn(const int nCol, const std::wstring& text, const int fmt = LVCFMT_LEFT, const int width = -1, const int sub = -1)
    {
        return InsertColumn(nCol, text.c_str(), fmt, width, sub);
    }
    bool DeleteColumn(const int nCol) { return static_cast<bool>(SendNativeMessage(LVM_DELETECOLUMN, static_cast<WPARAM>(nCol))); }
    bool GetColumn(const int nCol, LVCOLUMNW* p) const { return static_cast<bool>(SendNativeMessage(LVM_GETCOLUMN, static_cast<WPARAM>(nCol), p)); }
    bool SetColumn(const int nCol, const LVCOLUMNW* p) { return static_cast<bool>(SendNativeMessage(LVM_SETCOLUMN, static_cast<WPARAM>(nCol), p)); }
    int  GetColumnWidth(const int nCol) const { return static_cast<int>(SendNativeMessage(LVM_GETCOLUMNWIDTH, static_cast<WPARAM>(nCol))); }
    bool SetColumnWidth(const int nCol, const int cx) { return static_cast<bool>(SendNativeMessage(LVM_SETCOLUMNWIDTH, static_cast<WPARAM>(nCol), (LPARAM)cx)); }
    bool GetColumnOrder(std::span<int> order) const
    {
        return static_cast<bool>(SendNativeMessage(LVM_GETCOLUMNORDERARRAY, order.size(), order.data()));
    }
    bool SetColumnOrder(std::span<const int> order)
    {
        return static_cast<bool>(SendNativeMessage(LVM_SETCOLUMNORDERARRAY, order.size(), order.data()));
    }

    CHeaderCtrl GetHeader() const
    {
        return CHeaderCtrl(reinterpret_cast<HWND>(SendNativeMessage(LVM_GETHEADER)));
    }

    int GetFirstSelectedIndex() const { return GetNextItem(-1, LVNI_SELECTED); }
    int GetNextSelectedIndex(const int index) const { return GetNextItem(index, LVNI_SELECTED); }

protected:
    MessageResult OnNotify(WPARAM wParam, LPARAM lParam) override;
    void OnSize(UINT nType, int cx, int cy);
    LRESULT OnWindowPosChanged(WPARAM wParam, LPARAM lParam);
    void OnFitStretch();
    void OnLButtonDown(UINT nFlags, CPoint point);
    void OnMouseMove(UINT nFlags, CPoint point);
    void OnLButtonUp(UINT, CPoint);
    void OnRButtonDown(UINT, CPoint);
    void OnCaptureChanged(WindowRef);
    void OnTimer(UINT_PTR nIDEvent);
    void OnDestroy();

private:
    void ScheduleFitStretch(bool force = false);
    void UpdateDragSelect(CPoint point);
    struct DragMetrics { int top; int bottom; int rowHeight; };
    DragMetrics GetDragMetrics() const;

    static constexpr UINT WmFitStretch = WM_APP + 0x73;
    static constexpr UINT_PTR DragScrollTimerId = 0x74;
    int m_stretchColumn = -1;
    int m_minStretchWidth = 0;
    int m_snapThreshold = 0;
    int m_lastFitClientWidth = 0;
    int m_pendingSnapColumn = -1;
    int m_pendingSnapWidth = 0;
    bool m_snapped = true;
    bool m_fittingColumns = false;
    bool m_fitPending = false;
    RowDragSelect m_dragSelect;
    std::unordered_map<int, bool> m_dragSavedState;
};

class CDarkHeaderListCtrl : public CListCtrl
{
protected:
    MessageResult OnNotify(WPARAM wParam, LPARAM lParam) override;
};

// -----------------------------------------------------------------------------
//  CWaitCursor
// -----------------------------------------------------------------------------
class CWaitCursor final
{
public:
    CWaitCursor() : m_previous(SetCursor(LoadCursorW(nullptr, IDC_WAIT))) {}
    ~CWaitCursor() { SetCursor(m_previous); }
private:
    HCURSOR m_previous = nullptr;
    const ScopedValue<bool> m_waitCursorActive{ g_waitCursorActive, true };
};

class ScopedRedrawPause final
{
public:
    explicit ScopedRedrawPause(CWnd* window) : m_window(window) { m_window->SetRedraw(false); }
    ~ScopedRedrawPause() { m_window->SetRedraw(true); m_window->Invalidate(); }

    ScopedRedrawPause(const ScopedRedrawPause&) = delete;
    ScopedRedrawPause& operator=(const ScopedRedrawPause&) = delete;

private:
    CWnd* m_window;
};

// System Wake Lock that prevents the system from going to sleep
// while long-running operations are in progress.
class ScopedSystemWakeLock
{
public:
    explicit ScopedSystemWakeLock(const wchar_t* reason = L"WinDirStat operation in progress") noexcept
    {
        REASON_CONTEXT context{ .Version = POWER_REQUEST_CONTEXT_VERSION,
            .Flags = POWER_REQUEST_CONTEXT_SIMPLE_STRING };
        context.Reason.SimpleReasonString = const_cast<LPWSTR>(reason);
        m_request = ::PowerCreateRequest(&context);
        if (m_request == INVALID_HANDLE_VALUE) return;

        if (!::PowerSetRequest(m_request, m_type) &&
            !::PowerSetRequest(m_request, m_type = PowerRequestSystemRequired))
        {
            ::CloseHandle(m_request);
            m_request = INVALID_HANDLE_VALUE;
        }
    }

    ~ScopedSystemWakeLock() noexcept
    {
        if (m_request != INVALID_HANDLE_VALUE)
        {
            ::PowerClearRequest(m_request, m_type);
            ::CloseHandle(m_request);
        }
    }

    ScopedSystemWakeLock(const ScopedSystemWakeLock&) = delete;
    ScopedSystemWakeLock& operator=(const ScopedSystemWakeLock&) = delete;
    ScopedSystemWakeLock(ScopedSystemWakeLock&&) = delete;
    ScopedSystemWakeLock& operator=(ScopedSystemWakeLock&&) = delete;

private:
    HANDLE m_request = INVALID_HANDLE_VALUE;
    POWER_REQUEST_TYPE m_type = PowerRequestExecutionRequired;
};

class CBufferedDC final : public CDC
{
public:
    CBufferedDC(CDC& target, WindowRef window)
        : CDC(&target), m_target(target), m_bitmap(&target, window.GetClientRect().Width(),
            window.GetClientRect().Height()), m_rect(window.GetClientRect())
    {
        if (!*this || !m_bitmap) return;
        const HGDIOBJ previousBitmap = SelectObject(m_hDC, m_bitmap);
        if (previousBitmap == nullptr || previousBitmap == HGDI_ERROR) return;
        m_previousBitmap = static_cast<HBITMAP>(previousBitmap);
        SetViewportOrg(-m_rect.left, -m_rect.top);
    }
    ~CBufferedDC()
    {
        if (m_previousBitmap == nullptr) return;
        SetViewportOrg(0, 0);
        m_target.BitBlt(m_rect.left, m_rect.top, m_rect.Width(), m_rect.Height(), this, 0, 0, SRCCOPY);
        SelectObject(m_hDC, m_previousBitmap);
    }

    CBufferedDC(const CBufferedDC&) = delete;
    CBufferedDC& operator=(const CBufferedDC&) = delete;

private:
    CDC& m_target;
    CBitmap m_bitmap;
    HBITMAP m_previousBitmap = nullptr;
    CRect m_rect;
};

// Console output for writing output to the console, with support for rewriting lines and blocking user input.
class ConsoleOutput final
{
public:
    // Prints the specified formatted text to the console output, if open.
    template <typename... Args>
    void Print(const std::wformat_string<Args...> fmt, Args&&... args)
    {
        if (!IsOpen()) return;
        m_lineBuffer.clear();
        std::format_to(std::back_inserter(m_lineBuffer), fmt, std::forward<Args>(args)...);
        FlushRaw(m_lineBuffer);
    }

    // Prints the specified formatted text followed by a newline to the console output, if open.
    template <typename... Args>
    void PrintLine(const std::wformat_string<Args...> fmt, Args&&... args)
    {
        if (!IsOpen()) return;
        m_lineBuffer.clear();
        std::format_to(std::back_inserter(m_lineBuffer), fmt, std::forward<Args>(args)...);
        m_lineBuffer.append(L"\r\n");
        FlushRaw(m_lineBuffer);
    }

    // Updates the current line in the console output with the specified formatted text, if open and not redirected.
    template <typename... Args>
    void UpdateLine(const std::wformat_string<Args...> fmt, Args&&... args)
    {
        if (!IsOpen() || m_isRedirected) return;
        m_lineBuffer.assign(L"\r");
        std::format_to(std::back_inserter(m_lineBuffer), fmt, std::forward<Args>(args)...);
        m_lineBuffer.append(L"\x1b[K");
        FlushRaw(m_lineBuffer);
    }

    ~ConsoleOutput() noexcept { Close(); }

    bool Open(bool attached = false) noexcept; // Opens a console output for writing, if not already open.
    void Close(const bool redrawPrompt = false) noexcept; // Closes the console output, optionally redrawing the prompt if it was open and attached to a console.
    bool IsOpen() const noexcept; // Returns true if the console output is open and ready for writing.

    void BlockInput() noexcept;   // Blocks user input to the console output, preventing the user from typing or interacting with it.
    void UnblockInput() noexcept; // Unblocks user input to the console output, allowing the user to type and interact with it again.
    void PrintLine() noexcept;    // Prints a newline to the console output, if open.
    void ClearLine() noexcept;    // Clears the current line in the console output, if open and not redirected.

private:
    void FlushRaw(const std::wstring_view text) const noexcept;
    HHOOK m_hook = nullptr;
    HANDLE m_outHandle = INVALID_HANDLE_VALUE;
    bool m_isRedirected = false;
    std::wstring m_lineBuffer;
};

// A console spinner that displays a spinning animation in the console while a long-running operation is in progress.
class ConsoleSpinner final
{
public:
    ConsoleSpinner(const std::wstring_view label, std::function<int()> getPercent = {});
    ~ConsoleSpinner() noexcept { Stop(); }
    ConsoleSpinner(const ConsoleSpinner&) = delete;
    ConsoleSpinner& operator=(const ConsoleSpinner&) = delete;

    void Stop(bool isStdout = false) noexcept; // Stops the spinner and optionally writes a newline to stdout if isStdout is true.

private:
    ConsoleOutput m_console;
    std::jthread m_thread;
};

class NumericInputLimiter final
{
public:
    NumericInputLimiter() = delete;

    static void Attach(const WindowRef wnd, const ULONGLONG min, const ULONGLONG max,
        const bool allowEmpty = false, const std::optional<UINT> delay = std::nullopt);

private:
    static constexpr UINT_PTR SubclassId = 0x4E554D;

    struct SubclassData
    {
        ULONGLONG min = 0;
        ULONGLONG max = 0;
        size_t maxLen = 0;
        UINT delay = 0;
        UINT_PTR timerId = 0;
        bool allowEmpty = false;
        std::wstring textBuffer;

        SubclassData(const ULONGLONG minVal, const ULONGLONG maxVal, const size_t maxLenVal, const UINT delayVal, const UINT_PTR timerIdVal, const bool allowEmptyVal)
            : min(minVal), max(maxVal), maxLen(maxLenVal), delay(delayVal), timerId(timerIdVal), allowEmpty(allowEmptyVal)
        {
            textBuffer.reserve(24);
        }
    };

    static inline LRESULT CALLBACK SubclassProc(HWND hWnd, UINT uMsg,
        WPARAM wParam, LPARAM lParam, UINT_PTR uIdSubclass, DWORD_PTR dwRefData)
    {
        auto* const data = reinterpret_cast<SubclassData*>(dwRefData);
        if (!data) return DefSubclassProc(hWnd, uMsg, wParam, lParam);

        const WindowRef wnd(hWnd);

        auto triggerClamp = [&](const ULONGLONG targetVal)
        {
            MessageBeep(MB_OK);
            wnd.SetText(std::to_wstring(targetVal));
            wnd.SendMessage(EM_SETSEL, 0, -1);
        };

        auto validateAndEnforce = [&]()
        {
            if (const auto id = std::exchange(data->timerId, 0)) KillTimer(hWnd, id);

            const int textLen = GetWindowTextLengthW(hWnd);
            data->textBuffer.resize(static_cast<size_t>(textLen));

            if (textLen > 0) GetWindowTextW(hWnd, data->textBuffer.data(), textLen + 1);
            const std::wstring& string = data->textBuffer;
            if (string.empty() && data->allowEmpty) return;

            if (!string.empty())
            {
                const bool allDigits = std::ranges::all_of(string, [](const wchar_t ch) noexcept { return ch >= L'0' && ch <= L'9'; });
                if (!allDigits) return triggerClamp(data->min);
                errno = 0;
                const ULONGLONG value = std::wcstoull(string.c_str(), nullptr, 10);
                if (errno == ERANGE || value > data->max) return triggerClamp(data->max);
                if (string.front() == L'0' && (data->min > 0 || string.length() > 1))
                    return triggerClamp(std::max(data->min, value));
                if (value >= data->min) return;

                ULONGLONG maxReachable = value;
                for (size_t i = string.size(); i < data->maxLen && maxReachable < data->min; ++i)
                {
                    if (maxReachable > (std::numeric_limits<ULONGLONG>::max() - 9) / 10)
                    {
                        maxReachable = std::numeric_limits<ULONGLONG>::max();
                        break;
                    }
                    maxReachable = maxReachable * 10 + 9;
                }
                if (maxReachable >= data->min)
                {
                    data->timerId = reinterpret_cast<UINT_PTR>(data);
                    SetTimer(hWnd, data->timerId, data->delay, nullptr);
                    return;
                }
            }
            triggerClamp(data->min);
        };

        if (uMsg == WM_NCDESTROY)
        {
            const std::unique_ptr<SubclassData> owned(data);
            if (const auto id = std::exchange(data->timerId, 0)) KillTimer(hWnd, id);
            RemoveWindowSubclass(hWnd, &NumericInputLimiter::SubclassProc, uIdSubclass);
            return DefSubclassProc(hWnd, uMsg, wParam, lParam);
        }

        if (uMsg == WM_TIMER && wParam == data->timerId)
        {
            KillTimer(hWnd, std::exchange(data->timerId, 0));
            const std::wstring string = wnd.GetText();
            if (!string.empty() && std::wcstoull(string.c_str(), nullptr, 10) < data->min)
                triggerClamp(data->min);
            return 0;
        }

        if (uMsg == WM_KILLFOCUS)
        {
            if (const auto id = std::exchange(data->timerId, 0)) KillTimer(hWnd, id);
            const std::wstring string = wnd.GetText();
            if (string.empty() ? !data->allowEmpty : std::wcstoull(string.c_str(), nullptr, 10) < data->min)
                triggerClamp(data->min);
            return DefSubclassProc(hWnd, uMsg, wParam, lParam);
        }

        if (uMsg == WM_PASTE)
        {
            const std::wstring previous = wnd.GetText();
            DWORD selStart = 0, selEnd = 0;
            wnd.SendMessage(EM_GETSEL, reinterpret_cast<WPARAM>(&selStart), reinterpret_cast<LPARAM>(&selEnd));
            const LRESULT result = DefSubclassProc(hWnd, uMsg, wParam, lParam);
            const std::wstring pasted = wnd.GetText();
            if (!std::ranges::all_of(pasted, [](const wchar_t ch) noexcept { return ch >= L'0' && ch <= L'9'; }))
            {
                MessageBeep(MB_OK);
                wnd.SetText(previous);
                wnd.SendMessage(EM_SETSEL, selStart, selEnd);
                return result;
            }
            validateAndEnforce();
            return result;
        }

        auto isAnyOf = [](const auto val, const auto... set) noexcept { return ((std::cmp_equal(val, set)) || ...); };
        auto forwardAndValidate = [&]()
        {
            const LRESULT result = DefSubclassProc(hWnd, uMsg, wParam, lParam);
            validateAndEnforce();
            return result;
        };

        if (isAnyOf(uMsg, WM_CHAR, WM_CUT, WM_CLEAR)) return forwardAndValidate();
        if (uMsg == WM_KEYDOWN && wParam == VK_DELETE) return forwardAndValidate();
        if (uMsg == WM_NULL && wParam == SubclassId) return forwardAndValidate();

        return DefSubclassProc(hWnd, uMsg, wParam, lParam);
    }
};

// -----------------------------------------------------------------------------
//  Native common-dialog helpers
// -----------------------------------------------------------------------------
