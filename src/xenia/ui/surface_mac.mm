/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2022 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/ui/surface_mac.h"

#include <cmath>

#include "xenia/base/cvar.h"

#import <Cocoa/Cocoa.h>
#import <QuartzCore/QuartzCore.h>

DEFINE_bool(macos_surface_high_dpi, true,
            "Use the macOS display backing scale for the Metal presentation "
            "surface. Disabling this keeps the swapchain at the logical window "
            "size, improving presentation performance at lower output "
            "sharpness.",
            "UI");

namespace xe {
namespace ui {

static void ConfigureMetalLayerForView(CAMetalLayer* metal_layer,
                                       NSView* view) {
  if (!metal_layer || !view) {
    return;
  }

  NSRect bounds = [view bounds];
  CGFloat backing_scale = 1.0;
  if (cvars::macos_surface_high_dpi) {
    backing_scale = [[view window] backingScaleFactor];
    if (backing_scale <= 0.0) {
      backing_scale = [[NSScreen mainScreen] backingScaleFactor];
    }
    if (backing_scale <= 0.0) {
      backing_scale = 1.0;
    }
  }

  metal_layer.frame = bounds;
  metal_layer.contentsScale = backing_scale;
  metal_layer.drawableSize =
      CGSizeMake(bounds.size.width * backing_scale,
                 bounds.size.height * backing_scale);
  metal_layer.framebufferOnly = YES;
  metal_layer.opaque = YES;
}

bool MacNSViewSurface::GetSizeImpl(uint32_t& width_out,
                                   uint32_t& height_out) const {
  if (!view_) {
    width_out = 0;
    height_out = 0;
    return false;
  }

  NSRect surface_bounds = cvars::macos_surface_high_dpi
                              ? [view_ convertRectToBacking:[view_ bounds]]
                              : [view_ bounds];
  if (surface_bounds.size.width <= 0.0 || surface_bounds.size.height <= 0.0) {
    width_out = 0;
    height_out = 0;
    return false;
  }

  width_out = static_cast<uint32_t>(std::ceil(surface_bounds.size.width));
  height_out = static_cast<uint32_t>(std::ceil(surface_bounds.size.height));

  CALayer* layer = [view_ layer];
  if ([layer isKindOfClass:[CAMetalLayer class]]) {
    ConfigureMetalLayerForView(static_cast<CAMetalLayer*>(layer), view_);
  }

  return true;
}

CAMetalLayer* MacNSViewSurface::GetOrCreateMetalLayer() const {
  if (!view_) {
    return nullptr;
  }

  CALayer* layer = [view_ layer];
  if ([layer isKindOfClass:[CAMetalLayer class]]) {
    CAMetalLayer* metal_layer = static_cast<CAMetalLayer*>(layer);
    ConfigureMetalLayerForView(metal_layer, view_);
    return metal_layer;
  }

  CAMetalLayer* metal_layer = [CAMetalLayer layer];
  [view_ setWantsLayer:YES];
  [view_ setLayer:metal_layer];
  ConfigureMetalLayerForView(metal_layer, view_);

  return metal_layer;
}

}  // namespace ui
}  // namespace xe
