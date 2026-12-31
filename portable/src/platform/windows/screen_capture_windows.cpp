#include "platform/platform.h"

#include <QAtomicInt>
#include <QGuiApplication>
#include <QObject>
#include <QScreen>
#include <QString>
#include <QVector>

#include <memory>

#include <windows.h>
#include <dwmapi.h>
#include <objbase.h>
#include <uiautomationcore.h>
#include <uiautomationclient.h>

#include <algorithm>
#include <cstring>
#include <vector>

namespace sticky::platform {
namespace {

struct VirtualScreen {
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;
};

VirtualScreen virtualScreen() {
  return {GetSystemMetrics(SM_XVIRTUALSCREEN),
          GetSystemMetrics(SM_YVIRTUALSCREEN),
          GetSystemMetrics(SM_CXVIRTUALSCREEN),
          GetSystemMetrics(SM_CYVIRTUALSCREEN)};
}

// One display in both coordinate spaces. Qt's logical desktop is not a single
// scaled copy of the native one: every screen is divided by its own (rounded)
// scale factor, so on a mixed-DPI desktop a logical point cannot be converted
// with one global factor. Everything here goes through the GDI monitor
// rectangles instead, which are exact device pixels.
struct ScreenGeometry {
  QString name;
  QScreen* screen = nullptr;
  QRect logical;  // Qt logical points, global
  QRect native;   // device pixels, virtual-screen space
  qreal factor = 1.0;
};

QString screenSignature() {
  QString signature;
  for (QScreen* screen : QGuiApplication::screens()) {
    const QRect geometry = screen->geometry();
    signature += QString::number(reinterpret_cast<quintptr>(screen));
    signature += QStringLiteral("%1:%2,%3,%4,%5:%6;")
                     .arg(screen->name())
                     .arg(geometry.x())
                     .arg(geometry.y())
                     .arg(geometry.width())
                     .arg(geometry.height())
                     .arg(screen->devicePixelRatio());
  }
  return signature;
}

const QVector<ScreenGeometry>& screenGeometries() {
  static QVector<ScreenGeometry> cache;
  static QString signature;

  const QString current = screenSignature();
  if (current == signature && !cache.isEmpty()) return cache;

  QVector<QPair<QString, QRect>> monitors;
  EnumDisplayMonitors(
      nullptr, nullptr,
      [](HMONITOR monitor, HDC, LPRECT, LPARAM data) -> BOOL {
        MONITORINFOEXW info{};
        info.cbSize = sizeof(info);
        if (!GetMonitorInfoW(monitor, &info)) return TRUE;
        auto* out = reinterpret_cast<QVector<QPair<QString, QRect>>*>(data);
        out->push_back(
            {QString::fromWCharArray(info.szDevice),
             QRect(info.rcMonitor.left, info.rcMonitor.top,
                   info.rcMonitor.right - info.rcMonitor.left,
                   info.rcMonitor.bottom - info.rcMonitor.top)});
        return TRUE;
      },
      reinterpret_cast<LPARAM>(&monitors));

  QVector<ScreenGeometry> rebuilt;
  for (QScreen* screen : QGuiApplication::screens()) {
    const QRect logical = screen->geometry();
    if (logical.isEmpty()) continue;
    ScreenGeometry geometry;
    geometry.name = screen->name();
    geometry.screen = screen;
    geometry.logical = logical;
    geometry.factor = screen->devicePixelRatio();
    if (geometry.factor <= 0.0) geometry.factor = 1.0;
    for (const auto& monitor : monitors) {
      if (monitor.first == screen->name()) {
        geometry.native = monitor.second;
        break;
      }
    }
    if (geometry.native.isEmpty()) {
      // No GDI match (mirrored or virtual displays): fall back to scaling
      // the logical rectangle with the screen's own factor.
      geometry.native = QRect(qRound(logical.x() * geometry.factor),
                              qRound(logical.y() * geometry.factor),
                              qRound(logical.width() * geometry.factor),
                              qRound(logical.height() * geometry.factor));
    }
    rebuilt.push_back(geometry);
  }

  cache = rebuilt;
  signature = current;
  return cache;
}

const ScreenGeometry& nearestScreen(const QPoint& point,
                                   QRect ScreenGeometry::*member) {
  const QVector<ScreenGeometry>& screens = screenGeometries();
  int best = -1;
  int bestDistance = -1;
  for (qsizetype i = 0; i < screens.size(); ++i) {
    const QRect& rect = screens.at(i).*member;
    if (rect.contains(point)) return screens.at(i);
    // Qt leaves gaps between screens of different scale factors; take the
    // closest one so a point in a gap still maps somewhere sensible.
    const int dx = std::max(
        {rect.left() - point.x(), 0, point.x() - rect.right()});
    const int dy =
        std::max({rect.top() - point.y(), 0, point.y() - rect.bottom()});
    const int distance = dx + dy;
    if (best < 0 || distance < bestDistance) {
      best = static_cast<int>(i);
      bestDistance = distance;
    }
  }
  static const ScreenGeometry none;
  return best < 0 ? none : screens.at(best);
}

const ScreenGeometry& screenFor(const QPoint& globalPoint) {
  return nearestScreen(globalPoint, &ScreenGeometry::logical);
}

const ScreenGeometry& screenForNative(const QPoint& nativePoint) {
  return nearestScreen(nativePoint, &ScreenGeometry::native);
}

POINT toDevicePoint(const QPoint& globalPoint) {
  const ScreenGeometry& screen = screenFor(globalPoint);
  if (screen.logical.isEmpty()) {
    return POINT{globalPoint.x(), globalPoint.y()};
  }
  return POINT{screen.native.x() +
                   qRound((globalPoint.x() - screen.logical.x()) * screen.factor),
               screen.native.y() +
                   qRound((globalPoint.y() - screen.logical.y()) * screen.factor)};
}

QRect toLogicalRect(const RECT& bounds) {
  const QPoint center((bounds.left + bounds.right) / 2,
                      (bounds.top + bounds.bottom) / 2);
  const ScreenGeometry& screen = screenForNative(center);
  if (screen.logical.isEmpty()) {
    return QRect(bounds.left, bounds.top, bounds.right - bounds.left,
                 bounds.bottom - bounds.top);
  }
  const auto scale = [&screen](int native, int nativeOrigin, int logicalOrigin) {
    return logicalOrigin + qRound((native - nativeOrigin) / screen.factor);
  };
  const QPoint topLeft(
      scale(bounds.left, screen.native.left(), screen.logical.left()),
      scale(bounds.top, screen.native.top(), screen.logical.top()));
  const QPoint bottomRight(
      scale(bounds.right, screen.native.left(), screen.logical.left()),
      scale(bounds.bottom, screen.native.top(), screen.logical.top()));
  return QRect(topLeft, QSize(bottomRight.x() - topLeft.x(),
                             bottomRight.y() - topLeft.y()));
}

// The captured desktop: one top-down 32bpp DIB shared by every display
// capture. Each DisplayCapture::image is a QImage view into it (rows of the
// virtual screen, so the stride is the full width), which keeps the capture
// at zero copies after BitBlt.
struct DesktopBitmap {
  HBITMAP bitmap = nullptr;
  HDC dc = nullptr;
  uchar* bits = nullptr;
  int width = 0;
  QAtomicInt refs{1};
};

void releaseDesktopBitmap(void* info) {
  auto* dib = static_cast<DesktopBitmap*>(info);
  if (dib->refs.deref()) return;
  if (dib->dc) DeleteDC(dib->dc);
  if (dib->bitmap) DeleteObject(dib->bitmap);
  delete dib;
}

QImage viewOf(DesktopBitmap* dib, const QRect& local) {
  dib->refs.ref();
  const qsizetype stride = static_cast<qsizetype>(dib->width) * 4;
  const uchar* origin = dib->bits + static_cast<qsizetype>(local.y()) * stride +
                  static_cast<qsizetype>(local.x()) * 4;
  return QImage(origin, local.width(), local.height(), stride,
                QImage::Format_RGB32, releaseDesktopBitmap, dib);
}

bool isOwnWindow(HWND hwnd) {
  DWORD pid = 0;
  GetWindowThreadProcessId(hwnd, &pid);
  return pid == GetCurrentProcessId();
}

bool isCloaked(HWND hwnd) {
  BOOL cloaked = FALSE;
  if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked,
                                      sizeof(cloaked)))) {
    return cloaked != FALSE;
  }
  return false;
}

HWND windowBehindOverlay(const POINT& point) {
  for (HWND hwnd = GetTopWindow(nullptr); hwnd; hwnd = GetWindow(hwnd, GW_HWNDNEXT)) {
    if (!IsWindowVisible(hwnd) || IsIconic(hwnd) || isCloaked(hwnd)) continue;
    if (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TRANSPARENT) continue;
    RECT bounds{};
    if (!GetWindowRect(hwnd, &bounds) || !PtInRect(&bounds, point)) continue;
    if (isOwnWindow(hwnd)) {
      if (GetPropW(hwnd, L"StickySnapOverlay")) continue;
      return nullptr;
    }
    wchar_t name[64]{};
    GetClassNameW(hwnd, name, 64);
    if (wcscmp(name, L"Progman") == 0 || wcscmp(name, L"WorkerW") == 0) return nullptr;
    return hwnd;
  }
  return nullptr;
}

IUIAutomation* uiAutomation() {
  struct Session {
    IUIAutomation* automation = nullptr;
    bool initialized = SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED));
    Session() {
      CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER,
                       IID_PPV_ARGS(&automation));
      IUIAutomation2* settings = nullptr;
      if (automation && SUCCEEDED(automation->QueryInterface(IID_PPV_ARGS(&settings)))) {
        settings->put_ConnectionTimeout(100);
        settings->put_TransactionTimeout(100);
        settings->Release();
      }
    }
    ~Session() {
      if (automation) automation->Release();
      if (initialized) CoUninitialize();
    }
  };
  static Session session;
  return session.automation;
}

void findElementAt(IUIAutomationTreeWalker* walker, IUIAutomationElement* parent,
                   const POINT& point, RECT* best, int depth, int& remaining,
                   ULONGLONG started) {
  if (depth >= 16 || remaining <= 0 || GetTickCount64() - started >= 60) return;
  IUIAutomationElement* child = nullptr;
  walker->GetFirstChildElement(parent, &child);
  while (child) {
    --remaining;
    RECT bounds{};
    if (SUCCEEDED(child->get_CurrentBoundingRectangle(&bounds)) && PtInRect(&bounds, point) &&
        bounds.left >= best->left && bounds.top >= best->top &&
        bounds.right <= best->right && bounds.bottom <= best->bottom) {
      *best = bounds;
      findElementAt(walker, child, point, best, depth + 1, remaining, started);
    }
    IUIAutomationElement* next = nullptr;
    if (remaining > 0 && GetTickCount64() - started < 60)
      walker->GetNextSiblingElement(child, &next);
    child->Release();
    child = next;
  }
}

}  // namespace

bool ensureScreenCapturePermission() {
  // Windows has no screen-capture permission gate; BitBlt of the desktop
  // always works for the interactive user.
  return true;
}

QVector<DisplayCapture> captureDisplays(QString* error) {
  QVector<DisplayCapture> captures;
  const VirtualScreen vs = virtualScreen();
  if (vs.width <= 0 || vs.height <= 0) {
    if (error) *error = QObject::tr("屏幕截取不可用。");
    return captures;
  }

  HDC screenDc = GetDC(nullptr);
  if (!screenDc) {
    if (error) *error = QObject::tr("屏幕截取失败。");
    return captures;
  }

  BITMAPINFO info{};
  info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  info.bmiHeader.biWidth = vs.width;
  info.bmiHeader.biHeight = -vs.height;  // negative: top-down rows
  info.bmiHeader.biPlanes = 1;
  info.bmiHeader.biBitCount = 32;
  info.bmiHeader.biCompression = BI_RGB;

  std::unique_ptr<DesktopBitmap, decltype(&releaseDesktopBitmap)> owner(
      new DesktopBitmap, &releaseDesktopBitmap);
  auto* dib = owner.get();
  dib->width = vs.width;
  dib->bitmap = CreateDIBSection(screenDc, &info, DIB_RGB_COLORS,
                                 reinterpret_cast<void**>(&dib->bits), nullptr,
                                 0);
  dib->dc = dib->bitmap ? CreateCompatibleDC(screenDc) : nullptr;
  HGDIOBJ oldBitmap = dib->dc ? SelectObject(dib->dc, dib->bitmap) : nullptr;
  const bool blitted =
      dib->dc && BitBlt(dib->dc, 0, 0, vs.width, vs.height, screenDc, vs.x,
                         vs.y, SRCCOPY | CAPTUREBLT);

  GdiFlush();
  if (oldBitmap) SelectObject(dib->dc, oldBitmap);
  ReleaseDC(nullptr, screenDc);

  if (!blitted || !dib->bits) {
    if (error) *error = QObject::tr("屏幕截取失败。");
    return captures;
  }

  // GDI writes BGRA rows, which matches Format_RGB32 storage on
  // little-endian; RGB32 ignores the alpha byte BitBlt leaves untouched.
  for (const ScreenGeometry& screen : screenGeometries()) {
    const QRect local =
        screen.native.translated(-vs.x, -vs.y).intersected(
            QRect(0, 0, vs.width, vs.height));
    if (local.isEmpty()) continue;

    DisplayCapture capture;
    capture.screen = screen.screen;
    capture.geometry = screen.logical;
    capture.image = viewOf(dib, local);
    capture.dpr = static_cast<qreal>(local.width()) / screen.logical.width();
    captures.push_back(std::move(capture));
  }

  if (captures.isEmpty() && error && error->isEmpty()) {
    *error = QObject::tr("没有截取到任何显示器。");
  }
  return captures;
}

QRect windowAt(const QPoint& globalPoint) {
  const POINT point = toDevicePoint(globalPoint);
  HWND hwnd = windowBehindOverlay(point);
  if (!hwnd) return {};

  // Contract: a null rect when the point is over one of our own windows.
  if (isOwnWindow(hwnd)) return {};
  if (!IsWindowVisible(hwnd) || IsIconic(hwnd)) return {};

  const LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
  if (exStyle & WS_EX_TRANSPARENT) return {};
  if (isCloaked(hwnd)) return {};

  wchar_t className[64] = {};
  if (GetClassNameW(hwnd, className, 64) > 0 &&
      (wcscmp(className, L"Progman") == 0 || wcscmp(className, L"WorkerW") == 0)) {
    return {};  // the desktop itself
  }

  RECT bounds{};
  if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &bounds,
                                   sizeof(bounds)))) {
    if (!GetWindowRect(hwnd, &bounds)) return {};
  }

  return toLogicalRect(bounds);
}

bool ensureUiElementPermission() {
  // Windows 的 UI Automation 无需额外授权。
  return true;
}

QRect uiElementAt(const QPoint& globalPoint) {
  IUIAutomation* automation = uiAutomation();
  if (!automation) return {};

  const POINT point = toDevicePoint(globalPoint);
  HWND hwnd = windowBehindOverlay(point);
  if (!hwnd) return {};
  IUIAutomationElement* element = nullptr;
  if (FAILED(automation->ElementFromHandle(hwnd, &element)) || !element) return {};
  RECT bounds{};
  element->get_CurrentBoundingRectangle(&bounds);
  IUIAutomationTreeWalker* walker = nullptr;
  if (PtInRect(&bounds, point) &&
      SUCCEEDED(automation->get_ControlViewWalker(&walker)) && walker) {
    int remaining = 256;
    findElementAt(walker, element, point, &bounds, 0, remaining, GetTickCount64());
    walker->Release();
  }
  element->Release();

  if (bounds.right <= bounds.left || bounds.bottom <= bounds.top) {
    return {};
  }
  return toLogicalRect(bounds);
}

}  // namespace sticky::platform
