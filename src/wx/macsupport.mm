// Work around a stray non-Apple <uuid/uuid.h> (e.g. a libuuid install in
// /usr/local/include, which Apple clang searches before the SDK) shadowing
// the SDK header: pre-declare the type the SDK's hfs_format.h needs. The
// real SDK uuid.h honors the _UUID_STRING_T guard.
#include <sys/types.h>
#ifndef _UUID_STRING_T
#define _UUID_STRING_T
typedef __darwin_uuid_string_t uuid_string_t;
#endif

#include <cmath>
#include <sys/sysctl.h>
#import <Foundation/Foundation.h>
#import <Cocoa/Cocoa.h>
#import <QuartzCore/CAMetalLayer.h>
#import <IOKit/IOKitLib.h>

#include <wx/rawbmp.h>
#include <wx/log.h>

#include "wx/drawing.h"
#include "core/base/maybe_unused.h"
#include "wx/config/option-id.h"
#include "wx/config/option-proxy.h"
#include "wx/config/option.h"
#include "wx/wxvbam.h"

// True if any screen is capable of extended dynamic range (EDR / HDR).
//
// Use maximumPotentialExtendedDynamicRangeColorComponentValue, not
// maximumExtendedDynamicRangeColorComponentValue: the latter is the headroom
// *currently* allocated, which stays 1.0 until some layer actually requests EDR
// content, so it would report "no HDR" at startup even on an HDR display. The
// "potential" value reflects the display's capability regardless.
bool VbamProbeMacosHdr() {
    for (NSScreen* screen in [NSScreen screens]) {
        if (screen.maximumPotentialExtendedDynamicRangeColorComponentValue > 1.0)
            return true;
    }
    return false;
}

// True if the host CPU is Apple Silicon (arm64) -- even when this process is the
// x86_64 slice running under Rosetta 2, which a compile-time __x86_64__ check
// would misreport as Intel. hw.optional.arm64 is 1 on Apple Silicon and
// absent (or 0) on genuine Intel Macs.
bool VbamMacHostIsAppleSilicon() {
    int is_arm64 = 0;
    size_t sz = sizeof(is_arm64);
    if (sysctlbyname("hw.optional.arm64", &is_arm64, &sz, nullptr, 0) != 0)
        return false;  // sysctl absent -> genuine Intel
    return is_arm64 != 0;
}

// The screens the emulator's window covers: every one its frame overlaps, so a
// window spanning two displays gets both. Empty when there is no window yet; the
// window's own screen when it is minimized (its frame is then the Dock's).
static NSArray<NSScreen*>* WindowScreens() {
    NSWindow* window =
        wxGetApp().frame ? ((NSView*)wxGetApp().frame->GetHandle()).window : nil;
    if (!window)
        return @[];
    NSMutableArray<NSScreen*>* screens = [NSMutableArray array];
    if (!window.miniaturized) {
        for (NSScreen* screen in [NSScreen screens]) {
            if (NSIntersectsRect(screen.frame, window.frame))
                [screens addObject:screen];
        }
    }
    if (screens.count == 0 && window.screen)
        [screens addObject:window.screen];
    return screens;
}

// The display's EDR headroom -- a multiplier over SDR white (1.0 == no HDR). The
// EDR path clips content above this, so the headroom times our SDR-white nits is
// the display's usable peak in our luminance model. Uses the screen with the
// least headroom of those the window covers -- content brighter than that clips
// there -- else the brightest connected screen. Returns 1.0 when HDR is off or
// unsupported. "Potential" (capability) rather than the currently-allocated value.
//
// The screen is chosen by EdrScreen(), which VbamMacosDisplayFloorRatio() shares
// so the peak and the black floor always describe the same display.
static NSScreen* EdrScreen() {
    NSScreen* least = nil;
    for (NSScreen* screen in WindowScreens()) {
        if (!least || screen.maximumPotentialExtendedDynamicRangeColorComponentValue <
                          least.maximumPotentialExtendedDynamicRangeColorComponentValue)
            least = screen;
    }
    if (least)
        return least;

    NSScreen* best_screen = nil;
    double best = 1.0;
    for (NSScreen* screen in [NSScreen screens]) {
        double h = screen.maximumPotentialExtendedDynamicRangeColorComponentValue;
        if (h > best) {
            best = h;
            best_screen = screen;
        }
    }
    return best_screen;
}

// Whether every screen the window covers can show EDR; `count` gets how many it
// covers (0: no window yet, nothing known).
bool VbamMacosWindowOnEdrScreens(int* count) {
    NSArray<NSScreen*>* screens = WindowScreens();
    *count = static_cast<int>(screens.count);
    if (screens.count == 0)
        return false;
    for (NSScreen* screen in screens) {
        if (screen.maximumPotentialExtendedDynamicRangeColorComponentValue <= 1.0)
            return false;
    }
    return true;
}

double VbamMacosMaxEdrHeadroom() {
    NSScreen* screen = EdrScreen();
    return screen ? screen.maximumPotentialExtendedDynamicRangeColorComponentValue : 1.0;
}

// SDL, given an external Cocoa view, makes that view the host NSWindow's
// contentView (its macOS embedding model wraps/takes over a window), which
// detaches the entire wx view tree -- including the status bar -- from the
// window. We undo that after SDL sets up: capture the view SDL was handed, its
// original superview, and the window's original contentView before the takeover
// so it can be reattached.
//
// Capture just before SDL_CreateWindow. Retains the original contentView (SDL is
// about to displace it, dropping the window's reference); the superview and
// window are wx-owned and outlive this panel, so they are held weakly. Outputs
// are null when the view is not yet in a window (nothing to undo).
void VbamSdlCaptureViewState(void* sdl_view, void** out_window,
                             void** out_content_view, void** out_superview) {
    *out_window = nullptr;
    *out_content_view = nullptr;
    *out_superview = nullptr;
    NSView* v = (__bridge NSView*)sdl_view;
    NSWindow* w = v.window;
    if (!w)
        return;
    *out_window = (__bridge void*)w;
    *out_content_view = (void*)CFBridgingRetain(w.contentView);
    *out_superview = (__bridge void*)v.superview;
}

// Undo SDL's takeover: re-nest SDL's view under its original superview and put
// wx's original contentView back as the window's content. SDL keeps rendering
// into its now-nested view, and the wx tree (status bar) is live and laid out by
// wx again. Balances the contentView retain from capture.
void VbamSdlReattachViewState(void* sdl_view, void* window,
                              void* content_view, void* superview) {
    NSView* v = (__bridge NSView*)sdl_view;
    NSWindow* w = (__bridge NSWindow*)window;
    NSView* cv = (NSView*)CFBridgingRelease(content_view);
    NSView* sv = (__bridge NSView*)superview;
    if (!v || !w || !cv || !sv)
        return;
    if (v.superview != sv)
        [sv addSubview:v];
    if (w.contentView != cv)
        w.contentView = cv;
}

void VbamRemoveSdlMetalViews() {
    NSView* host = (NSView*)wxGetApp().frame->GetPanel()->GetHandle();
    if (!host)
        return;
    // Copy: removeFromSuperview mutates the live subviews array.
    for (NSView* sub in [[host.subviews copy] autorelease]) {
        // The wx panel subviews are plain (layer=nil); only SDL's leftover
        // metal view is CAMetalLayer-backed, so this targets it uniquely.
        if ([sub.layer isKindOfClass:[CAMetalLayer class]])
            [sub removeFromSuperview];
    }
}

// Find the HDR Static Metadata Data Block (extended tag 0x06) in an EDID's
// CTA-861 extension block(s). Returns a pointer to the block's payload -- the
// byte after the extended tag -- and its length in *payload_len, or null when
// the EDID has no such block.
//
// The payload is: [0] the supported-EOTF bitmap (bit0 SDR, bit1 traditional
// HDR, bit2 PQ (ST.2084), bit3 HLG), [1] the static metadata descriptors, then
// optionally [2] desired content max luminance, [3] max frame-average and [4]
// min luminance, each a code value the length says whether is present.
static const uint8_t* EdidHdrStaticMetadata(const uint8_t* edid, size_t len,
                                            size_t* payload_len) {
    if (len < 128)
        return nullptr;
    const int extensions = edid[126];
    for (int e = 1; e <= extensions; ++e) {
        const size_t base = static_cast<size_t>(e) * 128;
        if (base + 128 > len)
            break;
        const uint8_t* ext = edid + base;
        if (ext[0] != 0x02)              // CTA-861 extension tag
            continue;
        const int dtd_start = ext[2];    // end of the data-block collection
        if (dtd_start < 4)
            continue;
        size_t i = 4;
        while (i < static_cast<size_t>(dtd_start) && i < 128) {
            const uint8_t tag = ext[i] >> 5;
            const uint8_t blocklen = ext[i] & 0x1f;
            if (blocklen == 0)
                break;
            // Use-Extended-Tag block (tag 7), extended tag 0x06, with at least
            // the EOTF bitmap after it, and wholly inside the extension.
            if (tag == 7 && blocklen >= 2 && ext[i + 1] == 0x06 &&
                i + 1 + blocklen <= 128) {
                *payload_len = blocklen - 1;
                return ext + i + 2;
            }
            i += 1 + blocklen;
        }
    }
    return nullptr;
}

// True when an EDID advertises a PQ (SMPTE ST.2084) or HLG EOTF -- i.e. the
// display is intrinsically HDR-capable. This reflects the panel's hardware
// capability and is independent of the current macOS HDR mode, unlike the
// NSScreen EDR headroom (which collapses to 1.0 when HDR is off).
static bool EdidDeclaresHdr(const uint8_t* edid, size_t len) {
    size_t n = 0;
    const uint8_t* md = EdidHdrStaticMetadata(edid, len, &n);
    return md && (md[0] & 0x0c);         // PQ or HLG
}

// The panel's black floor as a fraction of its peak, from the HDR Static
// Metadata block: max = 50 * 2^(CV/32) cd/m², and min = max * (CV/255)^2 / 100
// (CTA-861-G 7.5.13). The min is only defined relative to the max, so the
// fraction is what the EDID actually states; 0 when either is absent.
static double EdidMinToMaxLuminance(const uint8_t* edid, size_t len) {
    size_t n = 0;
    const uint8_t* md = EdidHdrStaticMetadata(edid, len, &n);
    if (!md || n < 5 || md[2] == 0 || md[4] == 0)
        return 0.0;
    const double cv = md[4] / 255.0;
    return cv * cv / 100.0;
}

// True if a connected display is HDR-capable (per its EDID) but macOS is not
// currently presenting HDR -- i.e. the System Settings "High Dynamic Range"
// toggle is off. Detected as: no screen has EDR headroom (so VbamProbeMacosHdr
// would report unavailable) yet some display's EDID advertises HDR. Mirrors the
// Windows "supported but off" case so the dialog can suppress the "HDR not
// available" warning for a deliberate, reversible off-state.
bool VbamMacosHdrSupportedButOff() {
    // Any EDR headroom means HDR is actually on -- not the "off" case.
    for (NSScreen* screen in [NSScreen screens]) {
        if (screen.maximumPotentialExtendedDynamicRangeColorComponentValue > 1.0)
            return false;
    }
    // No headroom anywhere: is any connected panel HDR-capable in hardware?
    bool capable = false;
    io_iterator_t it = 0;
    if (IOServiceGetMatchingServices(kIOMainPortDefault,
            IOServiceMatching("IODisplay"), &it) == KERN_SUCCESS) {
        io_service_t svc;
        while ((svc = IOIteratorNext(it))) {
            CFMutableDictionaryRef props = NULL;
            if (IORegistryEntryCreateCFProperties(
                    svc, &props, kCFAllocatorDefault, 0) == KERN_SUCCESS && props) {
                NSData* edid = ((__bridge NSDictionary*)props)[@"IODisplayEDID"];
                if (edid && EdidDeclaresHdr(
                        static_cast<const uint8_t*>(edid.bytes), edid.length))
                    capable = true;
                CFRelease(props);
            }
            IOObjectRelease(svc);
            if (capable)
                break;
        }
        IOObjectRelease(it);
    }
    return capable;
}

// The black floor over the peak from the EDID of the IODisplay whose vendor,
// product and serial match -- where Intel Macs keep a display's EDID. 0 when
// there is no such display, or its EDID has no CTA-861 HDR block.
static double IODisplayFloorRatio(uint32_t vendor, uint32_t product, uint32_t serial) {
    double ratio = 0.0;
    io_iterator_t it = 0;
    if (IOServiceGetMatchingServices(kIOMainPortDefault,
            IOServiceMatching("IODisplay"), &it) != KERN_SUCCESS)
        return 0.0;
    io_service_t svc;
    while ((svc = IOIteratorNext(it))) {
        CFMutableDictionaryRef props = NULL;
        if (IORegistryEntryCreateCFProperties(
                svc, &props, kCFAllocatorDefault, 0) == KERN_SUCCESS && props) {
            NSDictionary* d = (__bridge NSDictionary*)props;
            // A missing serial reads as 0, as CGDisplaySerialNumber() reports
            // for a display without one.
            if ([d[@"DisplayVendorID"] unsignedIntValue] == vendor &&
                [d[@"DisplayProductID"] unsignedIntValue] == product &&
                [d[@"DisplaySerialNumber"] unsignedIntValue] == serial) {
                NSData* edid = d[@"IODisplayEDID"];
                if (edid)
                    ratio = EdidMinToMaxLuminance(
                        static_cast<const uint8_t*>(edid.bytes), edid.length);
            }
            CFRelease(props);
        }
        IOObjectRelease(svc);
        if (ratio > 0.0)
            break;
    }
    IOObjectRelease(it);
    return ratio;
}

// The same from the framebuffer, where Apple Silicon keeps it instead: no
// IODisplay and no raw EDID there, but the display coprocessor's decode of it
// in each framebuffer's DisplayAttributes -- ProductAttributes for the match
// (LegacyManufacturerID is the EDID vendor CGDisplayVendorNumber() reports) and
// Luminance for the range, in 16.16 fixed point: an LG HDR 4K reads Max
// 22526287 and Min 23290, 343.7 and 0.3554 nits, what its EDID says. Matched
// by IOMobileFramebuffer, which AppleCLCD2 on the M1 derives from, so later
// chips' framebuffer classes answer too (IOMobileFramebufferShim, which ioreg
// -c also shows it under, matches nothing through IOServiceMatching()). Only
// the framebuffer driving a display carries DisplayAttributes.
static double FramebufferFloorRatio(uint32_t vendor, uint32_t product, uint32_t serial) {
    double ratio = 0.0;
    io_iterator_t it = 0;
    if (IOServiceGetMatchingServices(kIOMainPortDefault,
            IOServiceMatching("IOMobileFramebuffer"), &it) != KERN_SUCCESS)
        return 0.0;
    io_service_t svc;
    while ((svc = IOIteratorNext(it))) {
        CFTypeRef attrs = IORegistryEntryCreateCFProperty(
            svc, CFSTR("DisplayAttributes"), kCFAllocatorDefault, 0);
        if (attrs) {
            NSDictionary* d = (__bridge NSDictionary*)attrs;
            if ([d isKindOfClass:[NSDictionary class]]) {
                NSDictionary* pa = d[@"ProductAttributes"];
                NSDictionary* lum = d[@"Luminance"];
                if ([pa isKindOfClass:[NSDictionary class]] &&
                    [lum isKindOfClass:[NSDictionary class]] &&
                    [pa[@"LegacyManufacturerID"] unsignedIntValue] == vendor &&
                    [pa[@"ProductID"] unsignedIntValue] == product &&
                    [pa[@"SerialNumber"] unsignedIntValue] == serial) {
                    // Both in the same fixed point, so the ratio needs no scale.
                    const double max = [lum[@"Max"] doubleValue];
                    const double min = [lum[@"Min"] doubleValue];
                    if (max > 0.0 && min > 0.0 && min < max)
                        ratio = min / max;
                }
            }
            CFRelease(attrs);
        }
        IOObjectRelease(svc);
        if (ratio > 0.0)
            break;
    }
    IOObjectRelease(it);
    return ratio;
}

// The black floor of the EDR screen (EdrScreen(), the one the peak comes from)
// as a fraction of its peak, or 0 when unknown. EDR exposes no floor, so this
// reads what the display reports of itself, matched to the screen's
// CGDirectDisplayID by vendor, product and serial: the EDID on an IODisplay
// (Intel), else the framebuffer's decoded DisplayAttributes (Apple Silicon).
// The caller multiplies it by the peak in the encoder's nits; a panel's
// contrast ratio is what survives EDR's relative model, where the physical
// nits behind SDR white move with the brightness setting.
//
// On Intel only displays with a CTA-861 HDR block answer; Apple's own panels
// describe themselves in DisplayID instead and stay at 0, keeping the
// zero-anchored dark end.
double VbamMacosDisplayFloorRatio() {
    NSScreen* screen = EdrScreen();
    if (!screen)
        return 0.0;
    NSNumber* num = screen.deviceDescription[@"NSScreenNumber"];
    if (!num)
        return 0.0;
    const CGDirectDisplayID did = num.unsignedIntValue;
    const uint32_t vendor = CGDisplayVendorNumber(did);
    const uint32_t product = CGDisplayModelNumber(did);
    const uint32_t serial = CGDisplaySerialNumber(did);

    const double ratio = IODisplayFloorRatio(vendor, product, serial);
    return ratio > 0.0 ? ratio : FramebufferFloorRatio(vendor, product, serial);
}

// macOS version checks. Not Metal-specific: the Vulkan (MoltenVK) path also
// relies on these, so they must exist even when the Metal renderer is absent.
bool is_macosx_1013_or_newer()
{
    // Mac OS X 10.13 version check
    if (NSAppKitVersionNumber >= 1561) {
        return true;
    }

    return false;
}

bool is_macosx_1012_or_newer()
{
    // Mac OS X 10.12 version check
    if (NSAppKitVersionNumber >= 1504) {
        return true;
    }

    return false;
}

bool is_macosx_11_or_newer()
{
    // macOS 11.0 version check
    if (NSAppKitVersionNumber >= 2022) {
        return true;
    }

    return false;
}

#ifndef NO_METAL
// Here rather than in panel.cpp with the rest of the panel: only this file sees the
// Objective-C members (drawing.h), and a constructor compiled where they are hidden leaves
// them unconstructed -- the present thread's std::thread and mutex included.
MetalDrawingPanel::MetalDrawingPanel(wxWindow* parent, int _width, int _height)
        : DrawingPanel(parent, _width, _height)
{
    memset(delta, 0xff, sizeof(delta));

    // wxImage is 24-bit RGB, so 24-bit is preferred.  Filters require
    // 16 or 32, though
    if (OPTION(kDispFilter) == config::Filter::kNone &&
        OPTION(kDispIFB) == config::Interframe::kNone &&
        !(hdr::HdrForWindow() && OPTION(kDispHDR))) {
        // changing from 32 to 24 does not require regenerating color tables.
        // HDR needs a 32-bit source for the encoder, so leave it forced to 32.
        systemColorDepth = (OPTION(kBitDepth) + 1) << 3;
    }

    DrawingPanelInit();
}

MetalDrawingPanel::~MetalDrawingPanel()
{
    // Before anything it draws with goes.
    StopPresenter();
    if (did_init)
    {
        // Wait for all pending GPU work to complete before releasing resources
        if (_commandQueue != nil) {
            // Finish any pending command buffers to prevent use-after-free
            id<MTLCommandBuffer> syncBuffer = [_commandQueue commandBuffer];
            [syncBuffer commit];
            [syncBuffer waitUntilCompleted];
        }

        // Clean up conversion buffer
        if (_conversion_buffer != NULL) {
            free(_conversion_buffer);
            _conversion_buffer = NULL;
        }

        if (metalView != nil) {
            [metalView removeFromSuperview];
            [metalView release];
            metalView = nil;
        }

        if (_texture != nil) {
            [_texture release];
            _texture = nil;
        }

        if (_vertices != nil) {
            [_vertices release];
            _vertices = nil;
        }

        if (_sampler != nil) {
            [_sampler release];
            _sampler = nil;
        }

        if (_pipelineState != nil) {
            [_pipelineState release];
            _pipelineState = nil;
        }
        if (_hdrEncodePipeline != nil) {
            [_hdrEncodePipeline release];
            _hdrEncodePipeline = nil;
        }

        if (_commandQueue != nil) {
            [_commandQueue release];
            _commandQueue = nil;
        }

        if (_device != nil) {
            [_device release];
            _device = nil;
        }

        if (metal_layer_ != nil) {
            [metal_layer_ release];
            metal_layer_ = nil;
        }

        did_init = false;
    }
}

void MetalDrawingPanel::EraseBackground(wxEraseEvent& ev)
{
    (void)ev; // unused params
    // do nothing, do not allow propagation
}

// The view's backing scale factor (2 or 3 on Retina/HiDPI). A CAMetalLayer's
// drawableSize is in physical pixels, so point sizes must be multiplied by this
// or the framebuffer comes up at half resolution and gets upscaled (soft).
static CGFloat MetalBackingScale(NSView* v) {
    CGFloat sf = v.window ? v.window.backingScaleFactor : 0.0;
    if (sf <= 0.0)
        sf = NSScreen.mainScreen.backingScaleFactor;
    return sf > 0.0 ? sf : 1.0;
}

void MetalDrawingPanel::CreateMetalView()
{
    view = (NSView *)wxGetApp().frame->GetPanel()->GetHandle();
    view.layerContentsPlacement = NSViewLayerContentsPlacementCenter;
    view.layer.backgroundColor = [NSColor colorWithCalibratedRed:0.0f
                                                           green:0.0f
                                                            blue:0.0f
                                                           alpha:0.0f].CGColor;

    metalView = [[MTKView alloc] init];

    // We drive rendering imperatively from DrawArea() (per emulated frame and on
    // paint), acquiring and presenting currentDrawable ourselves. Leave MTKView's
    // own CADisplayLink draw loop off, otherwise it cycles/presents drawables on
    // its vsync timer concurrently with our manual presents, which intermittently
    // leaves part of an older frame on screen (e.g. a stale strip at one edge).
    metalView.paused = YES;
    metalView.enableSetNeedsDisplay = NO;

    metalView.layer.backgroundColor = [NSColor colorWithCalibratedRed:0.0f
                                                                green:0.0f
                                                                 blue:0.0f
                                                                alpha:0.0f].CGColor;
    metalView.device = MTLCreateSystemDefaultDevice();

    // HDR / EDR: when requested and the screen has dynamic-range headroom, use a
    // float back buffer in linear extended-sRGB so values above 1.0 map to the
    // panel's extra brightness. The encoder produces matching scRGB fp16 data.
    metal_is_hdr_ = false;
    if (OPTION(kDispHDR)) {
        NSScreen* screen = view.window.screen ?: [NSScreen mainScreen];
        // Potential, not current: the layer has not requested EDR content yet,
        // so the current headroom is still 1.0 at this point.
        if (screen.maximumPotentialExtendedDynamicRangeColorComponentValue > 1.0)
            metal_is_hdr_ = true;
    }

    metalView.colorPixelFormat =
        metal_is_hdr_ ? MTLPixelFormatRGBA16Float : MTLPixelFormatRGBA8Unorm;

    if (metal_is_hdr_) {
        CAMetalLayer* hdrLayer = (CAMetalLayer*)metalView.layer;
        hdrLayer.wantsExtendedDynamicRangeContent = YES;
        CGColorSpaceRef cs =
            CGColorSpaceCreateWithName(kCGColorSpaceExtendedLinearDisplayP3);
        hdrLayer.colorspace = cs;
        if (cs) CGColorSpaceRelease(cs);
    }

    metalView.layerContentsRedrawPolicy = NSViewLayerContentsRedrawDuringViewResize;
    metalView.layerContentsPlacement = NSViewLayerContentsPlacementCenter;
    metalView.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    metalView.layer.autoresizingMask = kCALayerHeightSizable | kCALayerWidthSizable;
    metalView.layer.needsDisplayOnBoundsChange = YES;

    CAMetalLayer *metalLayer = (CAMetalLayer *)metalView.layer;
    metalLayer.device = metalView.device;
    metal_layer_ = [metalLayer retain];   // for RenderToDrawable(), off the main thread too

    // Enable VSync based on user preference
    metalLayer.displaySyncEnabled = OPTION(kPrefVsync);

    _device = [metalView.device retain];

    // The quad covers the whole view whatever the frame size: positions are
    // in units of the viewport size passed with them (_viewportSize, 1 x 1), not in
    // pixels of width * scale, which goes stale when `scale` changes after the
    // view is made -- as it does when DLSS NR runs at display size and a
    // resize or fullscreen changes the display factor.
    const AAPLVertex quadVertices[] =
    {
        // Positions, Texture coordinates
        { {  1.f, -1.f },  { 1.f, 1.f } },
        { { -1.f, -1.f },  { 0.f, 1.f } },
        { { -1.f,  1.f },  { 0.f, 0.f } },

        { {  1.f, -1.f },  { 1.f, 1.f } },
        { { -1.f,  1.f },  { 0.f, 0.f } },
        { {  1.f,  1.f },  { 1.f, 0.f } },
    };

    // Create a vertex buffer, and initialize it with the quadVertices array
    _vertices = [_device newBufferWithBytes:quadVertices
                                     length:sizeof(quadVertices)
                                    options:MTLResourceStorageModeShared];

    // Calculate the number of vertices by dividing the byte length by the size of each vertex
    _numVertices = sizeof(quadVertices) / sizeof(AAPLVertex);

    /// Create the render pipeline.

    @autoreleasepool {
        // Load the shaders from the default library
        id<MTLLibrary> defaultLibrary = [_device newDefaultLibrary];
        id<MTLFunction> vertexFunction = [defaultLibrary newFunctionWithName:@"vertexShader"];
        id<MTLFunction> fragmentFunction = [defaultLibrary newFunctionWithName:@"samplingShader"];

        // Set up a descriptor for creating a pipeline state object
        MTLRenderPipelineDescriptor *pipelineStateDescriptor = [[MTLRenderPipelineDescriptor alloc] init];
        pipelineStateDescriptor.label = @"Texturing Pipeline";
        pipelineStateDescriptor.vertexFunction = vertexFunction;
        pipelineStateDescriptor.fragmentFunction = fragmentFunction;
        pipelineStateDescriptor.colorAttachments[0].pixelFormat = metalView.colorPixelFormat;

        NSError *error = NULL;
        _pipelineState = [_device newRenderPipelineStateWithDescriptor:pipelineStateDescriptor
                                                                 error:&error];
        if (!_pipelineState) {
            wxLogError(_("Failed to create Metal pipeline state: %s"), [[error localizedDescription] UTF8String]);
            [pipelineStateDescriptor release];
            [fragmentFunction release];
            [vertexFunction release];
            [defaultLibrary release];
            return;
        }

        // Without it HDR is encoded on the CPU.
        id<MTLFunction> hdrFunction = [defaultLibrary newFunctionWithName:@"hdrEncodeScRGB"];
        if (hdrFunction != nil) {
            _hdrEncodePipeline = [_device newComputePipelineStateWithFunction:hdrFunction
                                                                        error:&error];
            [hdrFunction release];
        }

        // Release temporary objects
        [pipelineStateDescriptor release];
        [fragmentFunction release];
        [vertexFunction release];
        [defaultLibrary release];

        _commandQueue = [_device newCommandQueue];
    }

    // Create sampler for texture filtering (bilinear or nearest)
    MTLSamplerDescriptor *samplerDescriptor = [[MTLSamplerDescriptor alloc] init];
    samplerDescriptor.minFilter = OPTION(kDispBilinear) ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
    samplerDescriptor.magFilter = OPTION(kDispBilinear) ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
    samplerDescriptor.sAddressMode = MTLSamplerAddressModeClampToEdge;
    samplerDescriptor.tAddressMode = MTLSamplerAddressModeClampToEdge;
    _sampler = [_device newSamplerStateWithDescriptor:samplerDescriptor];
    [samplerDescriptor release];

    if (OPTION(kDispStretch) == false) {
        metalView.frame = view.frame;
        metalFrame = view.frame;
    } else {
        float scaleX = view.frame.size.width / (width * scale);
        float scaleY = view.frame.size.height / (height * scale);
        float scaleF = 0;
        if (scaleX < scaleY) {
            scaleF = scaleX;
        } else {
            scaleF = scaleY;
        }
        
        if (scaleF == 0) {
            scaleF = 1;
        }
        
        metalFrame.size.width = (width * scale) * scaleF;
        metalFrame.size.height = (height * scale) * scaleF;
        metalFrame.origin.x = (view.frame.size.width - metalFrame.size.width) / 2;
        metalFrame.origin.y = (view.frame.size.height - metalFrame.size.height) / 2;
        metalView.frame = metalFrame;
    }

    // drawableSize is in physical pixels: scale the point-sized frame by the
    // backing factor so the framebuffer (and the render viewport) is at native
    // resolution rather than half-res upscaled by Core Animation on Retina.
    const CGFloat sf = MetalBackingScale(view);
    const CGSize drawablePx =
        CGSizeMake(std::ceil(metalFrame.size.width * sf),
                   std::ceil(metalFrame.size.height * sf));

    metalView.wantsLayer = YES;
    metalView.layer.contentsScale = sf;
    metalView.autoResizeDrawable = NO;
    metalView.drawableSize = drawablePx;
    ((CAMetalLayer *)metalView.layer).drawableSize = drawablePx;

    _contentSize.x = drawablePx.width;
    _contentSize.y = drawablePx.height;
    _viewportSize.x = 1;  // see quadVertices in CreateMetalView()
    _viewportSize.y = 1;

    [view addSubview:metalView];
}

void MetalDrawingPanel::DrawingPanelInit()
{
    // Initialize Objective-C pointers to nil to prevent accessing uninitialized memory
    metalView = nil;
    _device = nil;
    _commandQueue = nil;
    _pipelineState = nil;
    _hdrEncodePipeline = nil;
    _texture = nil;
    _vertices = nil;
    _sampler = nil;
    _conversion_buffer = NULL;
    _conversion_buffer_size = 0;
    staging_ = std::make_shared<StagingPool>();

    CreateMetalView();
    present_fifo_ = OPTION(kPrefVsync);
    StartPresenter();

    // CreateMetalView() has decided metal_is_hdr_; fold the brightness settings
    // into the encoder and activate the scRGB encoding if HDR is on.
    UpdateHdrState();

    did_init = true;
}


id<MTLTexture> MetalDrawingPanel::CreateTextureWithData(void *data, NSUInteger bytesPerRow,
                                                        bool hdr_encode)
{
    // Create a new texture each frame to avoid GPU synchronization issues
    MTLTextureDescriptor *textureDescriptor = [[MTLTextureDescriptor alloc] init];
    // The HDR encode takes the 8-bit frame and writes the layer's format itself.
    textureDescriptor.pixelFormat =
        hdr_encode ? MTLPixelFormatRGBA8Unorm : metalView.colorPixelFormat;
    textureDescriptor.usage = MTLTextureUsageShaderRead;
    textureDescriptor.width = width * scale;
    textureDescriptor.height = height * scale;

    bool unified;
    if (@available(macOS 10.15, *))
        unified = _device.hasUnifiedMemory;
    else
        unified = _device.isLowPower;

    MTLRegion region = {
        { 0, 0, 0 },                   // MTLOrigin
        {(NSUInteger)(width * scale), (NSUInteger)(height * scale), 1} // MTLSize
    };

    id<MTLTexture> texture = nil;
    id<MTLCommandBuffer> commandBuffer = nil;

    if (unified) {
        texture = [_device newTextureWithDescriptor:textureDescriptor];
        [textureDescriptor release];

        // Upload pixel data to the new texture
        [texture replaceRegion:region
                    mipmapLevel:0
                      withBytes:data
                    bytesPerRow:bytesPerRow];

        if (!hdr_encode)
            return texture;
        commandBuffer = [_commandQueue commandBuffer];
        commandBuffer.label = @"VBAMUpload";
    } else {
        // With memory of its own the GPU gets the frame by a blit from a staging buffer.
        // replaceRegion copied it to video memory while the emulation thread waited: a
        // 2160x1440 frame (xBRZ 9x) took 7-11 ms over the Thunderbolt link of an eGPU,
        // and the game ran at 53 fps. The copy into the buffer takes under 2 ms, and the
        // blit runs ahead of the frame's render on the same queue.
        textureDescriptor.storageMode = MTLStorageModePrivate;
        texture = [_device newTextureWithDescriptor:textureDescriptor];
        [textureDescriptor release];

        const NSUInteger size = bytesPerRow * region.size.height;
        id<MTLBuffer> staging = nil;
        {
            std::lock_guard<std::mutex> lock(staging_->mutex);
            while (staging == nil && !staging_->free.empty()) {
                id<MTLBuffer> b = staging_->free.back();
                staging_->free.pop_back();
                if (b.length >= size)
                    staging = b;
                else
                    [b release];         // made for a smaller frame
            }
        }
        if (staging == nil)
            staging = [_device newBufferWithLength:size
                                           options:MTLResourceStorageModeShared |
                                                   MTLResourceCPUCacheModeWriteCombined];
        memcpy(staging.contents, data, size);

        commandBuffer = [_commandQueue commandBuffer];
        commandBuffer.label = @"VBAMUpload";
        id<MTLBlitCommandEncoder> blit = [commandBuffer blitCommandEncoder];
        [blit copyFromBuffer:staging
                sourceOffset:0
           sourceBytesPerRow:bytesPerRow
         sourceBytesPerImage:size
                  sourceSize:region.size
                   toTexture:texture
            destinationSlice:0
            destinationLevel:0
           destinationOrigin:region.origin];
        [blit endEncoding];

        std::shared_ptr<StagingPool> pool = staging_;
        [commandBuffer addCompletedHandler:^(id<MTLCommandBuffer>) {
            std::lock_guard<std::mutex> lock(pool->mutex);
            pool->free.push_back(staging);   // the reference passes to the pool
        }];
    }

    if (hdr_encode) {
        // hdr::EncodeScRGBFp16() on the GPU. The frame crosses to it at 4 bytes a
        // pixel instead of 8, and the CPU does none of the encode: at xBRZ 9x on an
        // eGPU that took 13-16 ms of CPU a frame, the fp16 frame 15 ms of the
        // Thunderbolt link, and the game ran at about 42 fps.
        MTLTextureDescriptor* encodedDescriptor =
            [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA16Float
                                                               width:region.size.width
                                                              height:region.size.height
                                                           mipmapped:NO];
        encodedDescriptor.storageMode = MTLStorageModePrivate;
        encodedDescriptor.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
        id<MTLTexture> encoded = [_device newTextureWithDescriptor:encodedDescriptor];

        const hdr::GpuTransfer transfer = hdr::GpuTransferParams(hdr::Encoding::kScRGBFp16);
        id<MTLComputeCommandEncoder> encoder = [commandBuffer computeCommandEncoder];
        [encoder setComputePipelineState:_hdrEncodePipeline];
        [encoder setTexture:texture atIndex:0];
        [encoder setTexture:encoded atIndex:1];
        [encoder setBytes:&transfer length:sizeof(transfer) atIndex:0];
        [encoder dispatchThreadgroups:MTLSizeMake((region.size.width + 15) / 16,
                                                  (region.size.height + 15) / 16, 1)
                threadsPerThreadgroup:MTLSizeMake(16, 16, 1)];
        [encoder endEncoding];

        [texture release];       // the command buffer keeps it until the kernel has run
        texture = encoded;
    }

    [commandBuffer commit];

    return texture;
}

void MetalDrawingPanel::OnSize(wxSizeEvent& ev)
{
    if (OPTION(kDispStretch) == false) {
        metalView.frame = view.frame;
        metalFrame = view.frame;
    } else {
        float scaleX = view.frame.size.width / (width * scale);
        float scaleY = view.frame.size.height / (height * scale);
        float scaleF = 0;
        if (scaleX < scaleY) {
            scaleF = scaleX;
        } else {
            scaleF = scaleY;
        }
        
        if (scaleF == 0) {
            scaleF = 1;
        }
        
        metalFrame.size.width = (width * scale) * scaleF;
        metalFrame.size.height = (height * scale) * scaleF;
        metalFrame.origin.x = (view.frame.size.width - metalFrame.size.width) / 2;
        metalFrame.origin.y = (view.frame.size.height - metalFrame.size.height) / 2;
        metalView.frame = metalFrame;
    }

    // Match CreateMetalView: drawable in physical pixels (native, not half-res).
    const CGFloat sf = MetalBackingScale(view);
    const CGSize drawablePx =
        CGSizeMake(std::ceil(metalFrame.size.width * sf),
                   std::ceil(metalFrame.size.height * sf));

    metalView.layer.contentsScale = sf;
    metalView.drawableSize = drawablePx;
    ((CAMetalLayer *)metalView.layer).drawableSize = drawablePx;

    _contentSize.x = drawablePx.width;
    _contentSize.y = drawablePx.height;
    _viewportSize.x = 1;  // see quadVertices in CreateMetalView()
    _viewportSize.y = 1;

    if (todraw) {
        DrawArea();
    }

    ev.Skip();
}

void MetalDrawingPanel::DrawArea(wxWindowDC& dc)
{
    (void)dc;
    DrawArea();
}

void MetalDrawingPanel::DrawArea()
{
    @autoreleasepool {
        uint32_t srcPitch = 0;

        if (!did_init)
            DrawingPanelInit();

        int inrb = (panel_color_depth_ == 8) ? 4 : (panel_color_depth_ == 16) ? 2 : (panel_color_depth_ == 24) ? 0 : 1;
        if (panel_color_depth_ == 8) {
            srcPitch = std::ceil((width + inrb) * scale * 1);
        } else if (panel_color_depth_ == 16) {
            srcPitch = std::ceil((width + inrb) * scale * 2);
        } else if (panel_color_depth_ == 24) {
            srcPitch = std::ceil(width * scale * 3);
        } else {
            srcPitch = std::ceil((width + inrb) * scale * 4);
        }

        if (panel_color_depth_ == 8) {
            // Idiomatic Metal: pre-allocate and reuse conversion buffer
            size_t required_size = (width * scale) * (height * scale) * sizeof(uint32_t);
            if (_conversion_buffer_size < required_size) {
                if (_conversion_buffer != NULL) {
                    free(_conversion_buffer);
                }
                _conversion_buffer = (uint32_t *)malloc(required_size);
                _conversion_buffer_size = required_size;
            }

            int pos = 0;
            int src_pos = 0;
            int scaled_border = (int)std::ceil(inrb * scale);
            // Skip 1 row of top border
            uint8_t *src = todraw + srcPitch;

            for (int y = 0; y < (height * scale); y++) {
                for (int x = 0; x < (width * scale); x++) {
#if wxBYTE_ORDER == wxLITTLE_ENDIAN
                    if (src[src_pos] == 0xff) {
                        _conversion_buffer[pos] = 0x00ffffff;
                    } else {
                        _conversion_buffer[pos] = (src[src_pos] & 0xe0) + ((src[src_pos] & 0x1c) << 11) + ((src[src_pos] & 0x3) << 22);
                    }
#else
                    if (src[src_pos] == 0xff) {
                        _conversion_buffer[pos] = 0xffffff00;
                    } else {
                        _conversion_buffer[pos] = ((src[src_pos] & 0xe0) << 24) + ((src[src_pos] & 0x1c) << 19) + ((src[src_pos] & 0x3) << 14);
                    }
#endif
                    pos++;
                    src_pos++;
                }
                src_pos += scaled_border;
            }

            // Release old texture and create new one with converted data
            if (_texture != nil) {
                [_texture release];
            }
            _texture = CreateTextureWithData(_conversion_buffer, (width * scale) * 4);
        } else if (panel_color_depth_ == 16) {
            // Idiomatic Metal: pre-allocate and reuse conversion buffer
            size_t required_size = (width * scale) * (height * scale) * sizeof(uint32_t);
            if (_conversion_buffer_size < required_size) {
                if (_conversion_buffer != NULL) {
                    free(_conversion_buffer);
                }
                _conversion_buffer = (uint32_t *)malloc(required_size);
                _conversion_buffer_size = required_size;
            }

            int pos = 0;
            int src_pos = 0;
            int scaled_border = (int)std::ceil(inrb * scale);
            // Skip 1 row of top border
            uint8_t *src = todraw + srcPitch;
            uint16_t *src16 = (uint16_t *)src;

            for (int y = 0; y < (height * scale); y++) {
                for (int x = 0; x < (width * scale); x++) {
#if wxBYTE_ORDER == wxLITTLE_ENDIAN
                    if (src16[src_pos] == 0x7fff) {
                        _conversion_buffer[pos] = 0x00ffffff;
                    } else {
                        _conversion_buffer[pos] = ((src16[src_pos] & 0x7c00) >> 7) + ((src16[src_pos] & 0x03e0) << 6) + ((src16[src_pos] & 0x1f) << 19);
                    }
#else
                    if (src16[src_pos] == 0x7fff) {
                        _conversion_buffer[pos] = 0xffffff00;
                    } else {
                        _conversion_buffer[pos] = ((src16[src_pos] & 0x7c00) << 17) + ((src16[src_pos] & 0x03e0) << 14) + ((src16[src_pos] & 0x1f) << 11);
                    }
#endif
                    pos++;
                    src_pos++;
                }
                src_pos += scaled_border;
            }

            // Release old texture and create new one with converted data
            if (_texture != nil) {
                [_texture release];
            }
            _texture = CreateTextureWithData(_conversion_buffer, (width * scale) * 4);
        } else if (panel_color_depth_ == 24) {
            // Idiomatic Metal: pre-allocate and reuse conversion buffer
            size_t required_size = (width * scale) * (height * scale) * 4; // RGBA
            if (_conversion_buffer_size < required_size) {
                if (_conversion_buffer != NULL) {
                    free(_conversion_buffer);
                }
                _conversion_buffer = (uint32_t *)malloc(required_size);
                _conversion_buffer_size = required_size;
            }

            int pos = 0;
            int src_pos = 0;
            // Skip 1 row of top border
            uint8_t *src = todraw + srcPitch;
            uint8_t *dst = (uint8_t *)_conversion_buffer;

            for (int y = 0; y < (height * scale); y++) {
                for (int x = 0; x < (width * scale); x++) {
                    dst[pos] = src[src_pos];
                    dst[pos+1] = src[src_pos+1];
                    dst[pos+2] = src[src_pos+2];
                    dst[pos+3] = 0;

                    pos += 4;
                    src_pos += 3;
                }
            }

            // Release old texture and create new one with converted data
            if (_texture != nil) {
                [_texture release];
            }
            _texture = CreateTextureWithData(_conversion_buffer, (width * scale) * 4);
        } else if (HdrActive() && metal_is_hdr_ && panel_color_depth_ == 32 &&
                   _hdrEncodePipeline != nil) {
            if (_texture != nil) {
                [_texture release];
            }
            _texture = CreateTextureWithData(todraw + srcPitch, srcPitch, true);
        } else if (HdrActive() && metal_is_hdr_ && panel_color_depth_ == 32) {
            // HDR: encode the corrected RGBA8 image to linear scRGB fp16
            // (8 bytes/pixel) matching the RGBA16Float EDR layer.
            int w = (int)(width * scale);
            int h = (int)(height * scale);
            size_t required_size = (size_t)w * h * 8;
            if (_conversion_buffer_size < required_size) {
                if (_conversion_buffer != NULL) free(_conversion_buffer);
                _conversion_buffer = (uint32_t*)malloc(required_size);
                _conversion_buffer_size = required_size;
            }
            hdr::EncodeScRGBFp16(todraw + srcPitch, srcPitch, w, h,
                                 (uint16_t*)_conversion_buffer, w * 8);
            if (_texture != nil) {
                [_texture release];
            }
            _texture = CreateTextureWithData(_conversion_buffer, w * 8);
        } else {
            // Release old texture and create new one
            // 32bpp todraw has borders; skip 1 row of top border
            if (_texture != nil) {
                [_texture release];
            }
            _texture = CreateTextureWithData(todraw + srcPitch, srcPitch);
        }

        if (present_thread_.joinable())
            Present(_texture, _contentSize);
        else
            RenderToDrawable(_texture, _contentSize);
    }
}

// Draws `texture` into the next drawable and presents it. On PresentLoop()'s thread, or
// on the emulation thread if that thread is not running.
void MetalDrawingPanel::RenderToDrawable(id<MTLTexture> texture, vector_uint2 content_size)
{
    @autoreleasepool {
        // Acquire the drawable straight from the CAMetalLayer rather than
        // MTKView.currentDrawable: with the view paused (no internal draw loop)
        // currentDrawable is only vended inside MTKView's own draw cycle and would
        // be nil here. nextDrawable gives us a fresh drawable per manual present,
        // with no contention from the view's vsync timer. The layer was taken when
        // the view was made, so the present thread need not touch the view.
        id<CAMetalDrawable> drawable = [(CAMetalLayer*)metal_layer_ nextDrawable];
        if (drawable == nil) {
            return;  // No drawable available, skip this frame
        }

        // Create a new command buffer for each render pass to the next drawable
        id<MTLCommandBuffer> commandBuffer = [_commandQueue commandBuffer];
        commandBuffer.label = @"VBAMFrame";

        // Create render pass descriptor with the drawable's texture
        MTLRenderPassDescriptor *renderPassDescriptor = [MTLRenderPassDescriptor renderPassDescriptor];
        renderPassDescriptor.colorAttachments[0].texture = drawable.texture;
        renderPassDescriptor.colorAttachments[0].loadAction = MTLLoadActionClear;
        renderPassDescriptor.colorAttachments[0].clearColor = MTLClearColorMake(0.0, 0.0, 0.0, 1.0);
        renderPassDescriptor.colorAttachments[0].storeAction = MTLStoreActionStore;

        // Create render encoder and encode rendering commands
        id<MTLRenderCommandEncoder> renderEncoder = [commandBuffer renderCommandEncoderWithDescriptor:renderPassDescriptor];
        renderEncoder.label = @"VBAMRenderEncoder";

        [renderEncoder setViewport:(MTLViewport){0.0, 0.0, (double)(content_size.x), (double)(content_size.y), 0.0, 1.0 }];
        [renderEncoder setRenderPipelineState:_pipelineState];

        [renderEncoder setVertexBuffer:_vertices
                                offset:0
                              atIndex:AAPLVertexInputIndexVertices];

        [renderEncoder setVertexBytes:&_viewportSize
                               length:sizeof(_viewportSize)
                              atIndex:AAPLVertexInputIndexViewportSize];

        [renderEncoder setFragmentTexture:texture
                                  atIndex:AAPLTextureIndexBaseColor];

        // Set the sampler for texture filtering
        [renderEncoder setFragmentSamplerState:_sampler
                                       atIndex:0];

        // Draw the quad
        [renderEncoder drawPrimitives:MTLPrimitiveTypeTriangle
                          vertexStart:0
                          vertexCount:_numVertices];

        [renderEncoder endEncoding];

        // Schedule presentation and commit to GPU
        [commandBuffer presentDrawable:drawable];
        [commandBuffer commit];
    }
}

void MetalDrawingPanel::StartPresenter()
{
    if (present_thread_.joinable())
        return;
    present_quit_ = false;
    present_thread_ = std::thread([this] { PresentLoop(); });
}

void MetalDrawingPanel::StopPresenter()
{
    if (!present_thread_.joinable())
        return;
    {
        std::lock_guard<std::mutex> lock(present_mutex_);
        present_quit_ = true;
    }
    present_cv_.notify_one();
    present_thread_.join();
    for (PendingFrame& f : present_pending_)
        [f.texture release];
    present_pending_.clear();
}

// Hands the frame to PresentLoop(). With vsync off it replaces one not taken yet; with
// vsync on it queues behind them, dropping the oldest past kPresentQueue.
void MetalDrawingPanel::Present(id<MTLTexture> texture, vector_uint2 content_size)
{
    id<MTLTexture> dropped = nil;
    {
        std::lock_guard<std::mutex> lock(present_mutex_);
        if (!present_pending_.empty() &&
            (!present_fifo_ || present_pending_.size() >= kPresentQueue)) {
            dropped = present_pending_.front().texture;
            present_pending_.pop_front();
        }
        present_pending_.push_back({[texture retain], content_size});
    }
    if (dropped != nil)
        [dropped release];
    present_cv_.notify_one();
}

void MetalDrawingPanel::PresentLoop()
{
    for (;;) {
        id<MTLTexture> texture = nil;
        vector_uint2 size;
        {
            std::unique_lock<std::mutex> lock(present_mutex_);
            present_cv_.wait(lock, [this] { return present_quit_ || !present_pending_.empty(); });
            if (present_quit_)
                return;
            texture = present_pending_.front().texture;   // the reference passes to this thread
            size = present_pending_.front().size;
            present_pending_.pop_front();
        }
        RenderToDrawable(texture, size);
        [texture release];
    }
}

DrawingPanel* NewMetalDrawingPanel(wxWindow* parent, int width, int height)
{
    return new MetalDrawingPanel(parent, width, height);
}
#endif

Quartz2DDrawingPanel::Quartz2DDrawingPanel(wxWindow* parent, int _width, int _height)
    : BasicDrawingPanel(parent, _width, _height)
{
    // BasicDrawingPanel never runs DrawingPanelInit(), so set the HDR state up
    // here (availability is already known from the startup probe).
    UpdateHdrState();
    // Mark initialized so GameArea runs the HDR "working" check
    // (EvaluateHdrRenderer): if this panel isn't presenting HDR while HDR is
    // available, it records the failure and falls back to another HDR renderer
    // (e.g. Metal or Vulkan).
    did_init = true;
}

bool Quartz2DDrawingPanel::SupportsHdr() const
{
    // Probe the EDR headroom of the screen this window is currently on, rather
    // than the global startup probe (which only checks the main screen). EDR is
    // presentable when the screen's maximum extended-dynamic-range component
    // value exceeds 1.0. Falls back to the main screen before the window is
    // placed (e.g. when called from the constructor's UpdateHdrState()).
    NSView* view =
        (NSView*)const_cast<Quartz2DDrawingPanel*>(this)->GetWindow()->GetHandle();
    NSScreen* screen = view ? view.window.screen : nil;
    if (!screen)
        screen = [NSScreen mainScreen];
    if (!screen)
        return false;
    return screen.maximumExtendedDynamicRangeColorComponentValue > 1.0;
}

void Quartz2DDrawingPanel::DrawImage(VBAM_MAYBE_UNUSED wxWindowDC& dc, wxImage* im)
{
    NSView *view = (NSView *)GetWindow()->GetHandle();
    size_t w    = std::ceil(width  * scale);
    size_t h    = std::ceil(height * scale);

    const bool hdr = HdrActive() && panel_color_depth_ == 32;

    CGDataProviderRef provider = nullptr;
    CGColorSpaceRef color_space = nullptr;
    CGImageRef image = nil;

    if (hdr) {
        // Enable an EDR, float-backed layer for the view.
        view.wantsLayer = YES;
        view.layer.contentsFormat = kCAContentsFormatRGBA16Float;
        if ([view.layer respondsToSelector:@selector(setWantsExtendedDynamicRangeContent:)])
            [view.layer setValue:@YES forKey:@"wantsExtendedDynamicRangeContent"];

        // Encode the corrected image to linear scRGB fp16 (RGBA halves).
        int rowlen = (int)std::ceil((width + 1) * scale);  // 1px filter border
        const uint8_t* tex_ptr = todraw + (size_t)rowlen * 4;
        int bpp = 0;
        const uint8_t* enc = EncodeHdr(tex_ptr, rowlen * 4, (int)w, (int)h, &bpp);

        provider = CGDataProviderCreateWithData(NULL, enc, w * h * 8, NULL);
        color_space = CGColorSpaceCreateWithName(kCGColorSpaceExtendedLinearDisplayP3);
        const CGBitmapInfo info = kCGBitmapByteOrder16Little |
                                  kCGBitmapFloatComponents |
                                  (CGBitmapInfo)kCGImageAlphaLast;
        image = CGImageCreate(w, h, 16, 64, w * 8, color_space, info,
                              provider, NULL, false, kCGRenderingIntentDefault);
    } else {
        size_t size = w * h * 3;
        provider = CGDataProviderCreateWithData(NULL, im->GetData(), size, NULL);
        color_space = CGColorSpaceCreateWithName(kCGColorSpaceGenericRGB);
        image = CGImageCreate(w, h, 8, 24, w * 3, color_space, kCGBitmapByteOrderDefault,
                              provider, NULL, true, kCGRenderingIntentDefault);
    }

    // draw the image
#if MAC_OS_X_VERSION_MIN_REQUIRED >= 101000
    CGContextRef context = [[NSGraphicsContext currentContext] CGContext];
#else
    [view lockFocus];

    CGContextRef context = (CGContextRef)[[NSGraphicsContext currentContext] graphicsPort];
#endif

    CGContextSaveGState(context);

    CGContextSetAllowsAntialiasing(context, false);
    CGContextSetRGBFillColor(context, 0, 0, 0, 1.0);
    CGContextSetRGBStrokeColor(context, 0, 0, 0, 1.0);

    CGContextTranslateCTM(context, 0, view.bounds.size.height);
    CGContextScaleCTM(context, 1.0, -1.0);

    CGContextDrawImage(context, NSRectToCGRect(view.bounds), image);

    CGContextRestoreGState(context);
    CGContextFlush(context);

    [view setNeedsDisplay:YES];

#if MAC_OS_X_VERSION_MIN_REQUIRED < 101000
    [view unlockFocus];
#endif

    // and release everything

    CGDataProviderRelease(provider);
    CGColorSpaceRelease(color_space);
    CGImageRelease(image);
}
