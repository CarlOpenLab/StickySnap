#include "platform/platform.h"

#import <CoreGraphics/CoreGraphics.h>
#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>
#import <ScreenCaptureKit/ScreenCaptureKit.h>

#include <QGuiApplication>
#include <QObject>
#include <QScreen>
#include <QString>

#include <algorithm>
#include <cstring>

namespace sticky::platform {
namespace {

QScreen* screenForFrame(CGRect frame) {
  const QRect rect(qRound(frame.origin.x), qRound(frame.origin.y),
                   qRound(frame.size.width), qRound(frame.size.height));
  QScreen* best = nullptr;
  int bestArea = 0;
  for (QScreen* screen : QGuiApplication::screens()) {
    const QRect overlap = screen->geometry().intersected(rect);
    const int area = overlap.width() * overlap.height();
    if (area > bestArea) {
      bestArea = area;
      best = screen;
    }
  }
  return best;
}

QImage imageFromCGImage(CGImageRef cgImage) {
  if (!cgImage) return {};
  const size_t width = CGImageGetWidth(cgImage);
  const size_t height = CGImageGetHeight(cgImage);
  if (width == 0 || height == 0) return {};

  const size_t bpp = CGImageGetBitsPerPixel(cgImage);
  const CGBitmapInfo info = CGImageGetBitmapInfo(cgImage);
  const CGBitmapInfo order = info & kCGBitmapByteOrderMask;
  const CGImageAlphaInfo alpha =
      static_cast<CGImageAlphaInfo>(info & kCGBitmapAlphaInfoMask);
  const bool fastBgra32 =
      bpp == 32 && order == kCGBitmapByteOrder32Little &&
      (alpha == kCGImageAlphaPremultipliedFirst ||
       alpha == kCGImageAlphaNoneSkipFirst);

  QImage image(static_cast<int>(width), static_cast<int>(height),
               QImage::Format_ARGB32_Premultiplied);
  if (fastBgra32) {
    CGDataProviderRef provider = CGImageGetDataProvider(cgImage);
    if (!provider) return {};
    CFDataRef data = CGDataProviderCopyData(provider);
    if (!data) return {};

    const uint8_t* bytes = CFDataGetBytePtr(data);
    const size_t stride = CGImageGetBytesPerRow(cgImage);
    for (size_t y = 0; y < height; ++y) {
      std::memcpy(image.scanLine(static_cast<int>(y)), bytes + y * stride,
                  width * 4);
    }
    CFRelease(data);
    return image;
  }

  // Fallback for HDR / 10-bit / non-BGRA displays: convert cleanly to 32-bit
  // premultiplied BGRA without losing pixel dimensions.
  CGColorSpaceRef colorSpace = CGImageGetColorSpace(cgImage);
  CGColorSpaceRef ownedSpace = nullptr;
  if (!colorSpace || CGColorSpaceGetModel(colorSpace) != kCGColorSpaceModelRGB) {
    ownedSpace = CGColorSpaceCreateDeviceRGB();
    colorSpace = ownedSpace;
  }
  CGContextRef context = CGBitmapContextCreate(
      image.bits(), width, height, 8, static_cast<size_t>(image.bytesPerLine()),
      colorSpace,
      static_cast<uint32_t>(kCGImageAlphaPremultipliedFirst) |
          static_cast<uint32_t>(kCGBitmapByteOrder32Little));
  if (ownedSpace) CGColorSpaceRelease(ownedSpace);
  if (!context) return {};
  CGContextSetBlendMode(context, kCGBlendModeCopy);
  CGContextDrawImage(context, CGRectMake(0, 0, width, height), cgImage);
  CGContextRelease(context);
  return image;
}

}  // namespace

bool ensureScreenCapturePermission() {
  if (CGPreflightScreenCaptureAccess()) return true;
  // An accessory app is not active, and macOS attaches the TCC alert to the
  // active app. Bring StickySnap forward so the prompt is actually visible.
  [NSApp activateIgnoringOtherApps:YES];
  CGRequestScreenCaptureAccess();
  return CGPreflightScreenCaptureAccess();
}

QVector<DisplayCapture> captureDisplays(QString* error) {
  QVector<DisplayCapture> captures;
  if (!CGPreflightScreenCaptureAccess()) {
    if (error) {
      *error = QObject::tr(
          "未授予「屏幕录制」权限。请在系统设置 > 隐私与安全性 > 屏幕录制 中"
          "允许 StickySnap。");
    }
    return captures;
  }

  __block SCShareableContent* content = nil;
  __block NSError* contentError = nil;
  dispatch_semaphore_t contentSem = dispatch_semaphore_create(0);
  [SCShareableContent
      getShareableContentExcludingDesktopWindows:NO
                             onScreenWindowsOnly:YES
                              completionHandler:^(SCShareableContent* result,
                                                  NSError* captureError) {
                                content = result;
                                contentError = captureError;
                                dispatch_semaphore_signal(contentSem);
                              }];
  if (dispatch_semaphore_wait(
          contentSem, dispatch_time(DISPATCH_TIME_NOW, 8 * NSEC_PER_SEC)) != 0) {
    if (error) *error = QObject::tr("读取显示器信息超时。");
    return captures;
  }
  if (contentError || !content) {
    if (error) {
      *error = contentError
                   ? QString::fromNSString(contentError.localizedDescription)
                   : QObject::tr("屏幕截取不可用。");
    }
    return captures;
  }

  NSMutableArray<SCWindow*>* ownWindows = [NSMutableArray array];
  const pid_t ownPid = getpid();
  for (SCWindow* window in content.windows) {
    SCRunningApplication* app = window.owningApplication;
    if (app && app.processID == ownPid) [ownWindows addObject:window];
  }

  for (SCDisplay* display in content.displays) {
    SCContentFilter* filter =
        [[SCContentFilter alloc] initWithDisplay:display
                               excludingWindows:ownWindows];
    QScreen* screen = screenForFrame(display.frame);

    // SCDisplay.width/height are in logical points, not backing pixels.
    // Multiply by pointPixelScale (or the screen DPR) so Retina displays
    // capture at full native resolution instead of a blurry 1x downscale.
    qreal scale = filter.pointPixelScale > 0.0f
                      ? static_cast<qreal>(filter.pointPixelScale)
                      : 1.0;
    if (screen && screen->devicePixelRatio() > scale) {
      scale = screen->devicePixelRatio();
    }
    const size_t pixelWidth =
        std::max<size_t>(1, static_cast<size_t>(qRound(display.width * scale)));
    const size_t pixelHeight =
        std::max<size_t>(1, static_cast<size_t>(qRound(display.height * scale)));

    SCStreamConfiguration* configuration = [[SCStreamConfiguration alloc] init];
    configuration.width = pixelWidth;
    configuration.height = pixelHeight;
    configuration.showsCursor = NO;
    configuration.scalesToFit = NO;
    configuration.captureResolution = SCCaptureResolutionBest;
    configuration.pixelFormat = kCVPixelFormatType_32BGRA;

    __block CGImageRef cgImage = NULL;
    __block NSError* captureError = nil;
    dispatch_semaphore_t captureSem = dispatch_semaphore_create(0);
    [SCScreenshotManager
        captureImageWithFilter:filter
                 configuration:configuration
             completionHandler:^(CGImageRef image, NSError* error) {
               if (image) cgImage = CGImageRetain(image);
               captureError = error;
               dispatch_semaphore_signal(captureSem);
             }];
    if (dispatch_semaphore_wait(
            captureSem, dispatch_time(DISPATCH_TIME_NOW, 8 * NSEC_PER_SEC)) !=
        0) {
      if (error) *error = QObject::tr("截取显示器超时。");
      continue;
    }
    if (captureError || !cgImage) {
      if (error) {
        *error = captureError
                     ? QString::fromNSString(captureError.localizedDescription)
                     : QObject::tr("屏幕截取失败。");
      }
      if (cgImage) CGImageRelease(cgImage);
      continue;
    }

    DisplayCapture capture;
    capture.image = imageFromCGImage(cgImage);
    CGImageRelease(cgImage);
    if (capture.image.isNull()) continue;

    const CGRect frame = display.frame;
    capture.geometry = QRect(qRound(frame.origin.x), qRound(frame.origin.y),
                             qRound(frame.size.width),
                             qRound(frame.size.height));
    capture.screen = screen;
    if (capture.geometry.width() > 0) {
      capture.dpr = static_cast<qreal>(capture.image.width()) /
                    static_cast<qreal>(capture.geometry.width());
    }
    captures.push_back(std::move(capture));
  }

  if (captures.isEmpty() && error && error->isEmpty()) {
    *error = QObject::tr("没有截取到任何显示器。");
  }
  return captures;
}

QRect windowAt(const QPoint& globalPoint) {
  CFArrayRef windows = CGWindowListCopyWindowInfo(
      kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements,
      kCGNullWindowID);
  if (!windows) return {};

  const pid_t ownPid = getpid();
  QRect found;
  for (NSDictionary* info in (__bridge NSArray*)windows) {
    const int layer = [info[(__bridge NSString*)kCGWindowLayer] intValue];
    if (layer != 0) continue;

    const pid_t pid = [info[(__bridge NSString*)kCGWindowOwnerPID] intValue];
    if (pid == ownPid) continue;

    CGRect bounds;
    if (!CGRectMakeWithDictionaryRepresentation(
            (__bridge CFDictionaryRef)info[(__bridge NSString*)kCGWindowBounds],
            &bounds)) {
      continue;
    }
    if (bounds.size.width < 2.0 || bounds.size.height < 2.0) continue;

    const QRect rect(qRound(bounds.origin.x), qRound(bounds.origin.y),
                     qRound(bounds.size.width), qRound(bounds.size.height));
    if (rect.contains(globalPoint)) {
      found = rect;
      break;
    }
  }
  CFRelease(windows);
  return found;
}

}  // namespace sticky::platform
