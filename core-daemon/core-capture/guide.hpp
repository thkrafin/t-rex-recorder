#pragma once
#include <algorithm>
#include <windowsx.h>

// Both the picker and the privacy indicator are local-only. Never draw over
// or change Windows' own WGC indicator; inset the corner marks instead.
struct CaptureGuide {
  static constexpr COLORREF clear = RGB(255, 0, 255);
  static constexpr COLORREF gold = RGB(255, 215, 142);
  static constexpr COLORREF mint = RGB(155, 247, 211);
  HWND hwnd = nullptr;
  RECT screen{}, area{};
  POINT start{};
  int edgeX = 0, edgeY = 0;
  mutable RECT confirm{};
  bool interactive = false, dragging = false, accepted = false;
  static constexpr LONG minimum = 32;

  ~CaptureGuide() { close(); }
  void close() {
    if (hwnd) {
      SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
      DestroyWindow(hwnd);
      hwnd = nullptr;
    }
  }
  void open(RECT bounds, bool picker) {
    close();
    screen = bounds;
    interactive = picker;
    dragging = accepted = false;
    confirm = {};
    area = {};
    WNDCLASSW wc{};
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpfnWndProc = proc;
    wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32515));
    wc.lpszClassName = L"TRexCaptureGuide";
    check(RegisterClassW(&wc) || GetLastError() == ERROR_CLASS_ALREADY_EXISTS,
          "Capture guide class");
    DWORD extra = WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_LAYERED;
    if (!picker)
      extra |= WS_EX_NOACTIVATE | WS_EX_TRANSPARENT;
    hwnd = CreateWindowExW(extra, wc.lpszClassName, L"T-Rex Recorder", WS_POPUP,
                           bounds.left, bounds.top, bounds.right - bounds.left,
                           bounds.bottom - bounds.top, nullptr, nullptr,
                           wc.hInstance, nullptr);
    check(hwnd, "Cannot create capture guide");
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    if (!SetLayeredWindowAttributes(hwnd, clear, picker ? 175 : 218,
                                    LWA_COLORKEY | LWA_ALPHA) ||
        !SetWindowDisplayAffinity(hwnd, WDA_EXCLUDEFROMCAPTURE)) {
      close();
      check(!picker, "Windows couldn't exclude the picker from capture");
      return;
    }
    ShowWindow(hwnd, picker ? SW_SHOW : SW_SHOWNOACTIVATE);
    if (picker)
      SetForegroundWindow(hwnd);
  }
  void place(RECT bounds, bool visible) {
    if (!hwnd)
      return;
    if (visible && !EqualRect(&bounds, &screen)) {
      screen = bounds;
      SetWindowPos(hwnd, HWND_TOPMOST, bounds.left, bounds.top,
                   bounds.right - bounds.left, bounds.bottom - bounds.top,
                   SWP_NOACTIVATE);
      InvalidateRect(hwnd, nullptr, FALSE);
    }
    if (visible != bool(IsWindowVisible(hwnd)))
      ShowWindow(hwnd, visible ? SW_SHOWNOACTIVATE : SW_HIDE);
  }
  void draw(HDC dc) const {
    RECT box{};
    GetClientRect(hwnd, &box);
    auto brush = static_cast<HBRUSH>(GetStockObject(DC_BRUSH));
    SetDCBrushColor(dc, interactive ? RGB(11, 19, 29) : clear);
    FillRect(dc, &box, brush);
    int unit = std::max(1, MulDiv(2, GetDpiForWindow(hwnd), 96));
    RECT outline = box;
    if (interactive) {
      if (dragging || valid()) {
        outline = area;
        SetDCBrushColor(dc, clear);
        FillRect(dc, &outline, brush);
        SetDCBrushColor(dc, mint);
        FrameRect(dc, &outline, brush);
      }
      std::wstring message = dragging || valid()
          ? std::to_wstring(area.right - area.left) + L" × " +
                std::to_wstring(area.bottom - area.top) + L" px"
          : L"Drag to select an area     ·     Esc to cancel";
      if (dragging && !valid())
        message += L"     ·     Minimum 32 × 32";
      if (!dragging && valid())
        message += L"   ·   Drag edges to resize   ·   Click here or Enter to apply   ·   Esc";
      auto font = CreateFontW(-8 * unit, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE,
                              FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                              CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                              DEFAULT_PITCH, L"Segoe UI");
      auto old = SelectObject(dc, font);
      SIZE size{};
      GetTextExtentPoint32W(dc, message.c_str(), int(message.size()), &size);
      LONG x = (box.right - size.cx) / 2;
      LONG y = (dragging || valid()) && area.top < 36 * unit ? box.bottom - 26 * unit
                                               : 16 * unit;
      confirm = {x - 9 * unit, y - 5 * unit, x + size.cx + 9 * unit, y + size.cy + 5 * unit};
      auto pen = SelectObject(dc, GetStockObject(NULL_PEN));
      auto bg = SelectObject(dc, brush);
      SetDCBrushColor(dc, RGB(4, 11, 17));
      RoundRect(dc, x - 9 * unit, y - 5 * unit, x + size.cx + 9 * unit,
                y + size.cy + 5 * unit, 12 * unit, 12 * unit);
      SetBkMode(dc, TRANSPARENT);
      SetTextColor(dc, mint);
      TextOutW(dc, x, y, message.c_str(), int(message.size()));
      SelectObject(dc, pen);
      SelectObject(dc, bg);
      SelectObject(dc, old);
      DeleteObject(font);
      if (!dragging && !valid())
        return;
    }
    if (outline.right - outline.left < minimum ||
        outline.bottom - outline.top < minimum)
      return;
    InflateRect(&outline, -2 * unit, -2 * unit);
    int arm = std::min<LONG>(13 * unit, std::min(outline.right - outline.left,
                                                outline.bottom - outline.top) / 3);
    if (arm < 2 * unit)
      return;
    auto pen = CreatePen(PS_SOLID, unit, interactive ? mint : gold);
    auto old = SelectObject(dc, pen);
    for (int sx : {1, -1})
      for (int sy : {1, -1}) {
        LONG x = sx > 0 ? outline.left : outline.right;
        LONG y = sy > 0 ? outline.top : outline.bottom;
        int r = std::min(4 * unit, arm);
        POINT corner[] = {{x + sx * r, y}, {x, y}, {x, y}, {x, y + sy * r}};
        MoveToEx(dc, x + sx * arm, y, nullptr);
        LineTo(dc, x + sx * r, y);
        PolyBezier(dc, corner, 4);
        MoveToEx(dc, x, y + sy * r, nullptr);
        LineTo(dc, x, y + sy * arm);
      }
    SelectObject(dc, old);
    DeleteObject(pen);
  }
  bool valid() const {
    return area.right - area.left >= minimum && area.bottom - area.top >= minimum;
  }
  void edges(POINT p) {
    edgeX = edgeY = 0;
    RECT hit = area;
    int margin = MulDiv(10, GetDpiForWindow(hwnd), 96);
    InflateRect(&hit, margin, margin);
    if (!valid() || !PtInRect(&hit, p))
      return;
    edgeX = abs(p.x - area.left) <= margin ? -1 : abs(p.x - area.right) <= margin ? 1 : 0;
    edgeY = abs(p.y - area.top) <= margin ? -1 : abs(p.y - area.bottom) <= margin ? 1 : 0;
  }
  void move(LPARAM l) {
    LONG x = std::clamp<LONG>(GET_X_LPARAM(l), 0, screen.right - screen.left);
    LONG y = std::clamp<LONG>(GET_Y_LPARAM(l), 0, screen.bottom - screen.top);
    if (edgeX || edgeY) {
      if (edgeX < 0) area.left = std::min(x, area.right - minimum);
      if (edgeX > 0) area.right = std::max(x, area.left + minimum);
      if (edgeY < 0) area.top = std::min(y, area.bottom - minimum);
      if (edgeY > 0) area.bottom = std::max(y, area.top + minimum);
    } else {
      area = {std::min(start.x, x), std::min(start.y, y), std::max(start.x, x),
              std::max(start.y, y)};
    }
    if (hwnd)
      InvalidateRect(hwnd, nullptr, FALSE);
  }
  static LRESULT CALLBACK proc(HWND h, UINT msg, WPARAM w, LPARAM l) {
    auto self = reinterpret_cast<CaptureGuide *>(GetWindowLongPtrW(h, GWLP_USERDATA));
    if (!self)
      return DefWindowProcW(h, msg, w, l);
    if (msg == WM_NCDESTROY)
      self->hwnd = nullptr;
    if (msg == WM_PAINT) {
      PAINTSTRUCT ps{};
      HDC dc = BeginPaint(h, &ps);
      self->draw(dc);
      EndPaint(h, &ps);
      return 0;
    }
    if (self->interactive) {
      POINT pt{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
      if (!self->dragging && self->valid() &&
          ((msg == WM_KEYDOWN && w == VK_RETURN) ||
           (msg == WM_LBUTTONDOWN && PtInRect(&self->confirm, pt)))) {
        self->accepted = true;
        self->close();
        return 0;
      }
      if (msg == WM_MOUSEMOVE && !self->dragging) {
        self->edges(pt);
        int x = self->edgeX, y = self->edgeY;
        int cursor = self->valid() && PtInRect(&self->confirm, pt) ? 32649 :
                     x && y ? (x == y ? 32642 : 32643) : x ? 32644 : y ? 32645 : 32515;
        SetCursor(LoadCursorW(nullptr, MAKEINTRESOURCEW(cursor)));
        return 0;
      }
      if (msg == WM_LBUTTONDOWN) {
        self->edges(pt);
        self->start = {GET_X_LPARAM(l), GET_Y_LPARAM(l)};
        SetCapture(h);
        self->dragging = GetCapture() == h;
        self->move(l);
        return 0;
      }
      if (self->dragging && (msg == WM_MOUSEMOVE || msg == WM_LBUTTONUP)) {
        self->move(l);
        if (msg == WM_LBUTTONUP) {
          self->dragging = false;
          ReleaseCapture();
          InvalidateRect(h, nullptr, FALSE);
        }
        return 0;
      }
      if (msg == WM_RBUTTONDOWN || msg == WM_DISPLAYCHANGE ||
          (msg == WM_KEYDOWN && w == VK_ESCAPE) ||
          (msg == WM_CAPTURECHANGED && self->dragging) ||
          (msg == WM_ACTIVATE && LOWORD(w) == WA_INACTIVE && IsWindowVisible(h))) {
        self->close();
        return 0;
      }
    } else if (msg == WM_NCHITTEST) {
      return HTTRANSPARENT;
    }
    return DefWindowProcW(h, msg, w, l);
  }
};
