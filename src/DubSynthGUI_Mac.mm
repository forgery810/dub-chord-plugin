// DubSynthGUI_Mac.mm - Native macOS Cocoa (NSView + CoreGraphics + CoreText) GUI Backend
// for Dub Synth (DUB-01), shared by both VST3 and AUv2 builds.
//
// SPDX-License-Identifier: MIT

#import <Cocoa/Cocoa.h>
#import <CoreGraphics/CoreGraphics.h>
#import <CoreText/CoreText.h>

#include "DubSynthGUI.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>

// Use distinct Objective-C class names between VST3 and AU bundles so hosts
// loading both plugin formats in the same process never collide in the ObjC runtime.
#if defined(DUBSYNTH_AU_BUILD)
  #define DUBSYNTH_NSVIEW_CLASS ForgeryDubSynthAUNSView
#else
  #define DUBSYNTH_NSVIEW_CLASS ForgeryDubSynthVST3NSView
#endif

@interface DUBSYNTH_NSVIEW_CLASS : NSView {
@public
    dubsynth::DubSynthPlugView* owner_;
    dubsynth::mac_gui::Host*    host_;
    NSTimer*                    timer_;
    NSTrackingArea*             trackingArea_;
}
- (instancetype)initWithFrame:(NSRect)frame
                        owner:(dubsynth::DubSynthPlugView*)owner
                         host:(dubsynth::mac_gui::Host*)host;
- (void)startRefreshTimer;
- (void)stopRefreshTimer;
- (void)detachOwner;
@end

namespace dubsynth {
namespace mac_gui {

struct Host
{
    DubSynthPlugView*      owner       = nullptr;
    DUBSYNTH_NSVIEW_CLASS* nsView      = nil;
    CGContextRef           cgCtx       = nullptr;
    CGColorSpaceRef        colorSpace  = nullptr;
    uint32_t*              pixels      = nullptr;
    int                    bufW        = 0;
    int                    bufH        = 0;
    CTFontRef              fonts[5]    = { nullptr, nullptr, nullptr, nullptr, nullptr };
};

static CTFontRef createFont(const char* primaryName, const char* fallbackName, CGFloat sizePt, CTFontSymbolicTraits traits)
{
    CFStringRef name = CFStringCreateWithCString(kCFAllocatorDefault, primaryName, kCFStringEncodingUTF8);
    CTFontRef base = CTFontCreateWithName(name, sizePt, nullptr);
    CFRelease(name);
    if (!base && fallbackName)
    {
        CFStringRef fb = CFStringCreateWithCString(kCFAllocatorDefault, fallbackName, kCFStringEncodingUTF8);
        base = CTFontCreateWithName(fb, sizePt, nullptr);
        CFRelease(fb);
    }
    if (!base)
        base = CTFontCreateUIFontForLanguage(kCTFontUIFontSystem, sizePt, nullptr);
    if (base && traits != 0)
    {
        CTFontRef styled = CTFontCreateCopyWithSymbolicTraits(base, sizePt, nullptr, traits, traits);
        if (styled)
        {
            CFRelease(base);
            base = styled;
        }
    }
    return base;
}

static void releaseFonts(Host* host)
{
    if (!host) return;
    for (int i = 0; i < 5; ++i)
    {
        if (host->fonts[i])
        {
            CFRelease(host->fonts[i]);
            host->fonts[i] = nullptr;
        }
    }
}

Host* createHost(DubSynthPlugView* owner)
{
    auto* h = new Host();
    h->owner = owner;
    h->colorSpace = CGColorSpaceCreateDeviceRGB();
    return h;
}

void destroyHost(Host* host)
{
    if (!host) return;
    detach(host);
    releaseBuffer(host);
    if (host->colorSpace)
    {
        CGColorSpaceRelease(host->colorSpace);
        host->colorSpace = nullptr;
    }
    delete host;
}

bool attachToParent(Host* host, void* parentNSView, int w, int h)
{
    if (!host || !parentNSView) return false;
    @autoreleasepool
    {
        detach(host);
        NSView* parent = (__bridge NSView*)parentNSView;
        NSRect frame = NSMakeRect(0, 0, (CGFloat)w, (CGFloat)h);
        DUBSYNTH_NSVIEW_CLASS* view = [[DUBSYNTH_NSVIEW_CLASS alloc] initWithFrame:frame
                                                                             owner:host->owner
                                                                              host:host];
        if (!view) return false;
        [view setAutoresizingMask:(NSViewWidthSizable | NSViewHeightSizable)];
        [parent addSubview:view];
        host->nsView = view;
        [view startRefreshTimer];
        return true;
    }
}

void* createStandaloneView(Host* host, int w, int h)
{
    if (!host) return nullptr;
    @autoreleasepool
    {
        detach(host);
        NSRect frame = NSMakeRect(0, 0, (CGFloat)w, (CGFloat)h);
        DUBSYNTH_NSVIEW_CLASS* view = [[DUBSYNTH_NSVIEW_CLASS alloc] initWithFrame:frame
                                                                             owner:host->owner
                                                                              host:host];
        if (!view) return nullptr;
        [view setAutoresizingMask:(NSViewWidthSizable | NSViewHeightSizable)];
        host->nsView = view;
        [view startRefreshTimer];
        // Return retained (+1) NSView* for caller (AUCocoaUIBase autoreleases/transfers to host)
        return (__bridge_retained void*)view;
    }
}

void detach(Host* host)
{
    if (!host || !host->nsView) return;
    @autoreleasepool
    {
        DUBSYNTH_NSVIEW_CLASS* view = host->nsView;
        host->nsView = nil;
        [view stopRefreshTimer];
        [view detachOwner];
        if ([view superview] != nil)
            [view removeFromSuperview];
    }
}

void resizeView(Host* host, int w, int h)
{
    if (!host || !host->nsView) return;
    @autoreleasepool
    {
        NSRect f = [host->nsView frame];
        f.size.width  = (CGFloat)w;
        f.size.height = (CGFloat)h;
        [host->nsView setFrame:f];
        [host->nsView setNeedsDisplay:YES];
    }
}

void invalidate(Host* host)
{
    if (!host || !host->nsView) return;
    @autoreleasepool
    {
        [host->nsView setNeedsDisplay:YES];
    }
}

float backingScale(Host* host)
{
    if (!host || !host->nsView) return 1.0f;
    @autoreleasepool
    {
        NSWindow* win = [host->nsView window];
        if (win)
            return (float)[win backingScaleFactor];
        NSScreen* scr = [NSScreen mainScreen];
        if (scr)
            return (float)[scr backingScaleFactor];
        return 1.0f;
    }
}

void releaseBuffer(Host* host)
{
    if (!host) return;
    if (host->cgCtx)
    {
        CGContextRelease(host->cgCtx);
        host->cgCtx = nullptr;
    }
    if (host->pixels)
    {
        std::free(host->pixels);
        host->pixels = nullptr;
    }
    host->bufW = 0;
    host->bufH = 0;
    releaseFonts(host);
}

uint32_t* ensureBuffer(Host* host, int w, int h, float uiScale)
{
    if (!host || w <= 0 || h <= 0) return nullptr;
    if (host->cgCtx && host->pixels && host->bufW == w && host->bufH == h)
        return host->pixels;

    releaseBuffer(host);

    const size_t byteCount = (size_t)w * (size_t)h * sizeof(uint32_t);
    host->pixels = static_cast<uint32_t*>(std::calloc(1, byteCount));
    if (!host->pixels) return nullptr;

    // 32-bit little-endian xRGB (0xFFRRGGBB in uint32_t) matches DubSynthGUI::rgb() directly!
    const CGBitmapInfo bmpInfo = kCGBitmapByteOrder32Little | kCGImageAlphaNoneSkipFirst;
    host->cgCtx = CGBitmapContextCreate(
        host->pixels,
        (size_t)w,
        (size_t)h,
        8,
        (size_t)w * sizeof(uint32_t),
        host->colorSpace,
        bmpInfo);

    if (!host->cgCtx)
    {
        std::free(host->pixels);
        host->pixels = nullptr;
        return nullptr;
    }

    CGContextSetAllowsAntialiasing(host->cgCtx, true);
    CGContextSetShouldAntialias(host->cgCtx, true);
    CGContextSetAllowsFontSmoothing(host->cgCtx, true);
    CGContextSetShouldSmoothFonts(host->cgCtx, true);

    host->bufW = w;
    host->bufH = h;

    const CGFloat sc = (CGFloat)std::max(0.5f, uiScale);
    host->fonts[0] = createFont("HelveticaNeue-Bold",   "Helvetica-Bold",   std::max((CGFloat)9.0,  (CGFloat)std::lround(14.0 * sc)), kCTFontBoldTrait);
    host->fonts[1] = createFont("HelveticaNeue-Bold",   "Helvetica-Bold",   std::max((CGFloat)8.0,  (CGFloat)std::lround(11.0 * sc)), kCTFontBoldTrait);
    host->fonts[2] = createFont("HelveticaNeue-Medium", "Helvetica",        std::max((CGFloat)7.0,  (CGFloat)std::lround(10.0 * sc)), 0);
    host->fonts[3] = createFont("Menlo-Regular",        "Courier",          std::max((CGFloat)7.0,  (CGFloat)std::lround(10.0 * sc)), 0);
    host->fonts[4] = createFont("HelveticaNeue",        "Helvetica",        std::max((CGFloat)7.0,  (CGFloat)std::lround(9.0  * sc)), 0);

    return host->pixels;
}

void drawText(Host* host, const char* text, int px, int py, int pw, int ph,
              int fontId, uint32_t rgb24, uint32_t alignFlags)
{
    if (!host || !host->cgCtx || !text || !text[0] || pw <= 0 || ph <= 0) return;

    const int fIdx = std::max(0, std::min(4, fontId));
    CTFontRef font = host->fonts[fIdx];
    if (!font) return;

    CFStringRef cfStr = CFStringCreateWithCString(kCFAllocatorDefault, text, kCFStringEncodingUTF8);
    if (!cfStr) return;

    const CGFloat r = (CGFloat)((rgb24 >> 16) & 0xFFu) / 255.0;
    const CGFloat g = (CGFloat)((rgb24 >>  8) & 0xFFu) / 255.0;
    const CGFloat b = (CGFloat)((rgb24      ) & 0xFFu) / 255.0;
    CGFloat comps[4] = { r, g, b, 1.0 };
    CGColorRef cgCol = CGColorCreate(host->colorSpace, comps);

    const void* keys[2] = { kCTFontAttributeName, kCTForegroundColorAttributeName };
    const void* vals[2] = { font, cgCol };
    CFDictionaryRef attrs = CFDictionaryCreate(
        kCFAllocatorDefault, keys, vals, 2,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);

    CFAttributedStringRef attrStr = CFAttributedStringCreate(kCFAllocatorDefault, cfStr, attrs);
    CTLineRef line = CTLineCreateWithAttributedString(attrStr);

    CGFloat ascent = 0.0, descent = 0.0, leading = 0.0;
    const double lineW = CTLineGetTypographicBounds(line, &ascent, &descent, &leading);

    // CoreGraphics bitmap context has origin at bottom-left, whereas pixels_ is top-down
    // (row 0 = top of image, which CG maps to y = bufH - 1).
    const CGFloat cgRectY = (CGFloat)(host->bufH - (py + ph));
    CGFloat drawX = (CGFloat)px;
    if ((alignFlags & 0x0003u) == 0x0001u) // DT_CENTER
        drawX = (CGFloat)px + ((CGFloat)pw - (CGFloat)lineW) * 0.5;
    else if ((alignFlags & 0x0003u) == 0x0002u) // DT_RIGHT
        drawX = (CGFloat)(px + pw) - (CGFloat)lineW;

    const CGFloat textH = ascent + descent;
    const CGFloat drawY = cgRectY + ((CGFloat)ph - textH) * 0.5 + descent;

    CGContextSaveGState(host->cgCtx);
    CGContextClipToRect(host->cgCtx, CGRectMake((CGFloat)px, cgRectY, (CGFloat)pw, (CGFloat)ph));
    CGContextSetTextMatrix(host->cgCtx, CGAffineTransformIdentity);
    CGContextSetTextPosition(host->cgCtx, std::floor(drawX + 0.5), std::floor(drawY + 0.5));
    CTLineDraw(line, host->cgCtx);
    CGContextRestoreGState(host->cgCtx);

    CFRelease(line);
    CFRelease(attrStr);
    CFRelease(attrs);
    CGColorRelease(cgCol);
    CFRelease(cfStr);
}

void getScreenCursorPos(int& sx, int& sy)
{
    @autoreleasepool
    {
        const NSPoint pt = [NSEvent mouseLocation];
        // Flip Y so downward mouse movement yields positive delta (matching Win32 GetCursorPos)
        CGFloat primaryH = 0.0;
        NSArray<NSScreen*>* screens = [NSScreen screens];
        if ([screens count] > 0)
            primaryH = [[screens objectAtIndex:0] frame].size.height;
        sx = (int)std::lround(pt.x);
        sy = (int)std::lround(primaryH - pt.y);
    }
}

} // namespace mac_gui
} // namespace dubsynth

@implementation DUBSYNTH_NSVIEW_CLASS

- (instancetype)initWithFrame:(NSRect)frame
                        owner:(dubsynth::DubSynthPlugView*)owner
                         host:(dubsynth::mac_gui::Host*)host
{
    self = [super initWithFrame:frame];
    if (self)
    {
        owner_ = owner;
        host_  = host;
        timer_ = nil;
        trackingArea_ = nil;
        [self updateTrackingAreas];
    }
    return self;
}

- (void)dealloc
{
    [self stopRefreshTimer];
    if (trackingArea_)
    {
        [self removeTrackingArea:trackingArea_];
        trackingArea_ = nil;
    }
    owner_ = nullptr;
    host_  = nullptr;
}

- (BOOL)isFlipped
{
    return YES;
}

- (BOOL)isOpaque
{
    return YES;
}

- (BOOL)acceptsFirstResponder
{
    return YES;
}

- (BOOL)acceptsFirstMouse:(NSEvent*)event
{
    (void)event;
    return YES;
}

- (void)updateTrackingAreas
{
    [super updateTrackingAreas];
    if (trackingArea_)
    {
        [self removeTrackingArea:trackingArea_];
        trackingArea_ = nil;
    }
    const NSTrackingAreaOptions opts =
        NSTrackingMouseMoved | NSTrackingMouseEnteredAndExited |
        NSTrackingActiveInKeyWindow | NSTrackingActiveInActiveApp | NSTrackingInVisibleRect;
    trackingArea_ = [[NSTrackingArea alloc] initWithRect:[self bounds]
                                                 options:opts
                                                   owner:self
                                                userInfo:nil];
    [self addTrackingArea:trackingArea_];
}

- (void)startRefreshTimer
{
    if (timer_) return;
    timer_ = [NSTimer timerWithTimeInterval:(1.0 / 30.0)
                                     target:self
                                   selector:@selector(onRefreshTimer:)
                                   userInfo:nil
                                    repeats:YES];
    [[NSRunLoop mainRunLoop] addTimer:timer_ forMode:NSRunLoopCommonModes];
}

- (void)stopRefreshTimer
{
    if (timer_)
    {
        [timer_ invalidate];
        timer_ = nil;
    }
}

- (void)detachOwner
{
    owner_ = nullptr;
    host_  = nullptr;
}

- (void)onRefreshTimer:(NSTimer*)t
{
    (void)t;
    if (owner_) owner_->handlePlatformTimer();
}

- (void)setFrameSize:(NSSize)newSize
{
    [super setFrameSize:newSize];
    if (owner_)
        owner_->handlePlatformResize((int)std::lround(newSize.width), (int)std::lround(newSize.height));
}

- (void)drawRect:(NSRect)dirtyRect
{
    (void)dirtyRect;
    if (!owner_ || !host_) return;

    owner_->handlePlatformPaint();
    if (!host_->cgCtx) return;

    CGImageRef img = CGBitmapContextCreateImage(host_->cgCtx);
    if (!img) return;

    CGContextRef ctx = [[NSGraphicsContext currentContext] CGContext];
    if (ctx)
    {
        const NSRect b = [self bounds];
        CGContextSaveGState(ctx);
        // NSView is flipped (isFlipped == YES), so flip CTM when drawing the CGImage
        CGContextTranslateCTM(ctx, 0.0, b.size.height);
        CGContextScaleCTM(ctx, 1.0, -1.0);
        CGContextSetInterpolationQuality(ctx, kCGInterpolationHigh);
        CGContextDrawImage(ctx, CGRectMake(0.0, 0.0, b.size.width, b.size.height), img);
        CGContextRestoreGState(ctx);
    }
    CGImageRelease(img);
}

- (void)mouseDown:(NSEvent*)event
{
    if (!owner_) return;
    const NSPoint pt = [self convertPoint:[event locationInWindow] fromView:nil];
    const BOOL isRight = (([event modifierFlags] & NSEventModifierFlagControl) != 0);
    const BOOL isDbl   = ([event clickCount] >= 2);
    owner_->handlePlatformMouseDown((int)std::lround(pt.x), (int)std::lround(pt.y), isRight, isDbl);
}

- (void)rightMouseDown:(NSEvent*)event
{
    if (!owner_) return;
    const NSPoint pt = [self convertPoint:[event locationInWindow] fromView:nil];
    owner_->handlePlatformMouseDown((int)std::lround(pt.x), (int)std::lround(pt.y), true, false);
}

- (void)mouseDragged:(NSEvent*)event
{
    if (!owner_) return;
    const NSPoint pt = [self convertPoint:[event locationInWindow] fromView:nil];
    const NSEventModifierFlags mods = [event modifierFlags];
    const bool fine = ((mods & (NSEventModifierFlagShift | NSEventModifierFlagCommand)) != 0);
    owner_->handlePlatformMouseMove((int)std::lround(pt.x), (int)std::lround(pt.y), fine);
}

- (void)mouseMoved:(NSEvent*)event
{
    if (!owner_) return;
    const NSPoint pt = [self convertPoint:[event locationInWindow] fromView:nil];
    const NSEventModifierFlags mods = [event modifierFlags];
    const bool fine = ((mods & (NSEventModifierFlagShift | NSEventModifierFlagCommand)) != 0);
    owner_->handlePlatformMouseMove((int)std::lround(pt.x), (int)std::lround(pt.y), fine);
    if (owner_->isClientPointInResizeGrip((int)std::lround(pt.x), (int)std::lround(pt.y)))
        [[NSCursor crosshairCursor] set];
    else
        [[NSCursor arrowCursor] set];
}

- (void)mouseUp:(NSEvent*)event
{
    (void)event;
    if (owner_) owner_->handlePlatformMouseUp();
}

- (void)rightMouseUp:(NSEvent*)event
{
    (void)event;
    if (owner_) owner_->handlePlatformMouseUp();
}

- (void)scrollWheel:(NSEvent*)event
{
    if (!owner_) return;
    const NSPoint pt = [self convertPoint:[event locationInWindow] fromView:nil];
    CGFloat dy = [event scrollingDeltaY];
    if ([event hasPreciseScrollingDeltas])
        dy *= 0.1;
    if (std::fabs(dy) > 1e-4)
        owner_->handlePlatformWheel((int)std::lround(pt.x), (int)std::lround(pt.y), (float)dy);
}

@end
