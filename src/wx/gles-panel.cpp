// The OpenGL ES 2 renderer outside Android (GTK): for systems whose GPU
// drivers have OpenGL ES and no desktop OpenGL, such as ARM boards like the
// Raspberry Pi (ENABLE_GLES, on by default on ARM Linux), and ahead of the
// desktop OpenGL panel elsewhere. That panel is fixed-function OpenGL (display
// lists, glBegin()), which OpenGL ES 2 does not have, so this one draws the
// frame DrawingPanelBase::BuildImage() makes, 24-bit RGB, as a texture on a
// quad through a minimal shader, like the Android panel's QOpenGLWidget
// (widgets/android-gl.cpp).
//
// It does not use wx's OpenGL canvas, so it works the same whether wx was
// built with EGL or GLX: it is a plain panel that makes its own EGL display
// (eglGetPlatformDisplay() on GDK's X11 Display or wl_display), an OpenGL ES 2
// context, and a window surface on a native window of its own:
//
//  - X11: a child X window of the panel's, with the config's visual. Where 10-
//    bit deep color is on and EGL has an ES2 config of 10 bits per colour on a
//    depth-30 visual (the X screen at depth 30), it uses that: 10-bit SDR, the
//    8-bit frame scaled and filtered at 10 bits, as the OpenGL and Vulkan
//    panels' deep color does.
//  - Wayland: a subsurface of its own (desynchronized, no input region), with a
//    wl_egl_window, drawn on frame callbacks: EGL's swap interval is 0 and a
//    frame is skipped while the compositor has not yet asked for the next one,
//    as wx's EGL canvas does, so a hidden window never blocks the emulator.
//    HDR is presented as the desktop OpenGL panel presents it on Wayland: the
//    frame is re-encoded to 10-bit BT.2020 PQ (EncodeHdr()) and drawn on a
//    10-bit surface that is tagged BT.2020 PQ through wp_color_manager_v1, or
//    failing that, made with EGL_EXT_gl_colorspace_bt2020_pq. The 10-bit
//    texture needs OpenGL ES 3 or GL_EXT_texture_type_2_10_10_10_REV, which
//    Mesa gives an ES 2 request. Needs libwayland-egl (VBAM_GLES_WAYLAND_PANEL).
//
// EGL's bound API is per thread and the desktop OpenGL panel on wx's EGL canvas
// binds EGL_OPENGL_API, so every EGL call here runs with EGL_OPENGL_ES_API bound
// and puts back the API bound before. A display, config, context or surface
// that cannot be made, or a shader that does not build, marks the panel as
// failed and GameArea falls back to the next renderer.

#include "wx/wxvbam.h"
#include "core/base/maybe_unused.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

// drawing.h declares the X11 and Wayland panels too, so it needs their headers
// first, as in panel.cpp.
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#ifndef Status
#define Status int
#endif
#include <gdk/gdkx.h>
#include <gtk/gtk.h>

#include "wx/wayland.h"

#ifdef VBAM_GLES_WAYLAND_PANEL
#include <gdk/gdkwayland.h>
#include <wayland-client.h>
#include <wayland-egl.h>
#endif

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>

// The 10-bit texture format, from OpenGL ES 3 (sized) or
// GL_EXT_texture_type_2_10_10_10_REV on ES 2 (the type alone).
#ifndef GL_RGB10_A2
#define GL_RGB10_A2 0x8059
#endif
#ifndef GL_UNSIGNED_INT_2_10_10_10_REV
#define GL_UNSIGNED_INT_2_10_10_10_REV 0x8368
#endif

#ifndef EGL_PLATFORM_X11_KHR
#define EGL_PLATFORM_X11_KHR 0x31D5
#endif
#ifndef EGL_PLATFORM_WAYLAND_KHR
#define EGL_PLATFORM_WAYLAND_KHR 0x31D8
#endif
#ifndef EGL_GL_COLORSPACE
#define EGL_GL_COLORSPACE 0x309D
#endif
#ifndef EGL_GL_COLORSPACE_BT2020_PQ_EXT
#define EGL_GL_COLORSPACE_BT2020_PQ_EXT 0x3340
#endif

#include "wx/config/option-proxy.h"
#include "wx/drawing.h"
#include "wx/widgets/dpi-support.h"

namespace {

const char kVertexShader[] =
    "attribute vec2 aPos;\n"
    "attribute vec2 aUV;\n"
    "varying vec2 vUV;\n"
    "void main() {\n"
    "    vUV = aUV;\n"
    "    gl_Position = vec4(aPos, 0.0, 1.0);\n"
    "}\n";

const char kFragmentShader[] =
    "precision mediump float;\n"
    "varying vec2 vUV;\n"
    "uniform sampler2D uTex;\n"
    "void main() {\n"
    "    gl_FragColor = texture2D(uTex, vUV);\n"
    "}\n";

// The whole surface: GameArea already sizes the panel to the picture's aspect
// ratio, as it does for every renderer. The image's first row is its top.
const GLfloat kQuad[] = {
    // x,     y,    u,    v
    -1.0f, -1.0f, 0.0f, 1.0f,
     1.0f, -1.0f, 1.0f, 1.0f,
    -1.0f,  1.0f, 0.0f, 0.0f,
     1.0f,  1.0f, 1.0f, 0.0f,
};

GLuint CompileShader(GLenum type, const char* src) {
    GLuint shader = glCreateShader(type);
    if (!shader)
        return 0;

    glShaderSource(shader, 1, &src, nullptr);
    glCompileShader(shader);

    GLint ok = GL_FALSE;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[512] = {};
        glGetShaderInfoLog(shader, sizeof(log), nullptr, log);
        wxLogDebug(wxT("GLES: shader compile failed: %s"), wxString::FromUTF8(log));
        glDeleteShader(shader);
        return 0;
    }
    return shader;
}

GLuint BuildProgram() {
    const GLuint vs = CompileShader(GL_VERTEX_SHADER, kVertexShader);
    const GLuint fs = CompileShader(GL_FRAGMENT_SHADER, kFragmentShader);
    if (!vs || !fs) {
        if (vs)
            glDeleteShader(vs);
        if (fs)
            glDeleteShader(fs);
        return 0;
    }

    GLuint prog = glCreateProgram();
    glAttachShader(prog, vs);
    glAttachShader(prog, fs);
    glLinkProgram(prog);
    glDeleteShader(vs);
    glDeleteShader(fs);

    GLint ok = GL_FALSE;
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[512] = {};
        glGetProgramInfoLog(prog, sizeof(log), nullptr, log);
        wxLogDebug(wxT("GLES: program link failed: %s"), wxString::FromUTF8(log));
        glDeleteProgram(prog);
        return 0;
    }
    return prog;
}

// Binds EGL_OPENGL_ES_API for its scope and puts back the API bound before:
// eglCreateContext(), eglMakeCurrent(), eglSwapBuffers() and eglSwapInterval()
// go by the bound API, and the desktop OpenGL panel binds EGL_OPENGL_API.
class EsApiScope {
public:
    EsApiScope() : saved_(eglQueryAPI()) {
        if (saved_ != EGL_OPENGL_ES_API)
            eglBindAPI(EGL_OPENGL_ES_API);
    }
    ~EsApiScope() {
        if (saved_ != EGL_OPENGL_ES_API && saved_ != EGL_NONE)
            eglBindAPI(saved_);
    }
    EsApiScope(const EsApiScope&) = delete;
    EsApiScope& operator=(const EsApiScope&) = delete;

private:
    EGLenum saved_;
};

// The initialized EGL display of a native display, through
// eglGetPlatformDisplayEXT() where the client has EGL_EXT_platform_base, which
// does not guess the platform, else eglGetDisplay(). Never terminated: an EGL
// display is one per native display, shared with wx's EGL canvas.
EGLDisplay GetDisplay(EGLenum platform, void* native) {
    typedef EGLDisplay (*GetPlatformDisplayExt)(EGLenum, void*, const EGLint*);

    EGLDisplay dpy = EGL_NO_DISPLAY;
    const char* client = eglQueryString(EGL_NO_DISPLAY, EGL_EXTENSIONS);
    if (client && std::strstr(client, "EGL_EXT_platform_base")) {
        auto get = reinterpret_cast<GetPlatformDisplayExt>(
            eglGetProcAddress("eglGetPlatformDisplayEXT"));
        if (get)
            dpy = get(platform, native, nullptr);
    }
    if (dpy == EGL_NO_DISPLAY)
        dpy = eglGetDisplay((EGLNativeDisplayType)native);
    if (dpy == EGL_NO_DISPLAY)
        return EGL_NO_DISPLAY;

    EGLint major = 0, minor = 0;
    if (!eglInitialize(dpy, &major, &minor)) {
        wxLogDebug(wxT("GLES: eglInitialize failed (EGL error 0x%x)"),
                   static_cast<unsigned>(eglGetError()));
        return EGL_NO_DISPLAY;
    }
    return dpy;
}

VBAM_MAYBE_UNUSED bool HasEglExtension(EGLDisplay dpy, const char* name) {
    const char* exts = eglQueryString(dpy, EGL_EXTENSIONS);
    return exts && std::strstr(exts, name);
}

// An OpenGL ES 2 window config of exactly `bits` per colour that `accept`
// takes, without alpha where there is one. Matching the sizes exactly matters:
// eglChooseConfig() sorts the most colour bits first, so asking for 8 gives
// the 10-bit configs first.
template <class Accept>
EGLConfig ChooseConfig(EGLDisplay dpy, EGLint bits, Accept accept) {
    const EGLint attribs[] = {
        EGL_SURFACE_TYPE,    EGL_WINDOW_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
        EGL_RED_SIZE,        bits,
        EGL_GREEN_SIZE,      bits,
        EGL_BLUE_SIZE,       bits,
        EGL_NONE,
    };
    EGLint n = 0;
    if (!eglChooseConfig(dpy, attribs, nullptr, 0, &n) || n <= 0)
        return nullptr;
    std::vector<EGLConfig> configs(static_cast<size_t>(n));
    if (!eglChooseConfig(dpy, attribs, configs.data(), n, &n))
        return nullptr;

    EGLConfig best = nullptr;
    EGLint best_alpha = 0;
    for (EGLint i = 0; i < n; i++) {
        EGLint r = 0, g = 0, b = 0, a = 0;
        eglGetConfigAttrib(dpy, configs[i], EGL_RED_SIZE, &r);
        eglGetConfigAttrib(dpy, configs[i], EGL_GREEN_SIZE, &g);
        eglGetConfigAttrib(dpy, configs[i], EGL_BLUE_SIZE, &b);
        eglGetConfigAttrib(dpy, configs[i], EGL_ALPHA_SIZE, &a);
        if (r != bits || g != bits || b != bits || !accept(configs[i]))
            continue;
        if (!best || a < best_alpha) {
            best = configs[i];
            best_alpha = a;
        }
        if (best_alpha == 0)
            break;
    }
    return best;
}

// The TrueColor X visual of `config`, if it has one of `depth`.
bool X11VisualOf(Display* xdpy, EGLDisplay dpy, EGLConfig config, int depth,
                 XVisualInfo* out) {
    EGLint id = 0;
    if (!eglGetConfigAttrib(dpy, config, EGL_NATIVE_VISUAL_ID, &id) || !id)
        return false;
    XVisualInfo tmpl{};
    tmpl.visualid = static_cast<VisualID>(id);
    int n = 0;
    XVisualInfo* vi = XGetVisualInfo(xdpy, VisualIDMask, &tmpl, &n);
    if (!vi)
        return false;
    const bool ok = n > 0 && vi[0].depth == depth && vi[0].c_class == TrueColor;
    if (ok)
        *out = vi[0];
    XFree(vi);
    return ok;
}

#ifdef VBAM_GLES_WAYLAND_PANEL
long long NowMs() {
    return wxGetLocalTimeMillis().GetValue();
}

struct WlGlobals {
    wl_compositor* comp = nullptr;
    uint32_t comp_version = 0;
    wl_subcompositor* subcomp = nullptr;
};

void WlGlobal(void* data, wl_registry* reg, uint32_t name, const char* iface,
              uint32_t version) {
    auto* g = static_cast<WlGlobals*>(data);
    if (std::strcmp(iface, wl_compositor_interface.name) == 0 && !g->comp) {
        // v3 for wl_surface.set_buffer_scale; nothing newer is needed.
        g->comp_version = std::min<uint32_t>(version, 3);
        g->comp = static_cast<wl_compositor*>(
            wl_registry_bind(reg, name, &wl_compositor_interface, g->comp_version));
    } else if (std::strcmp(iface, wl_subcompositor_interface.name) == 0 && !g->subcomp) {
        g->subcomp = static_cast<wl_subcompositor*>(
            wl_registry_bind(reg, name, &wl_subcompositor_interface, 1));
    }
}
void WlGlobalRemove(void*, wl_registry*, uint32_t) {}
const wl_registry_listener kWlRegistryListener = { WlGlobal, WlGlobalRemove };
#endif  // VBAM_GLES_WAYLAND_PANEL

}  // namespace

#ifdef VBAM_GLES_WAYLAND_PANEL
struct GlesWaylandCallbacks {
    static void FrameDone(void* data, wl_callback* cb, uint32_t) {
        auto* panel = static_cast<GLESDrawingPanel*>(data);
        if (panel->wl_frame_cb_ == cb)
            panel->wl_frame_cb_ = nullptr;
        wl_callback_destroy(cb);
    }
};

namespace {
const wl_callback_listener kFrameListener = { &GlesWaylandCallbacks::FrameDone };
}  // namespace
#endif

bool VbamGlesX11DeepColor() {
    GdkDisplay* gd = gdk_display_get_default();
    if (!gd || !GDK_IS_X11_DISPLAY(gd))
        return false;
    Display* xdpy = GDK_DISPLAY_XDISPLAY(gd);
    EGLDisplay dpy = GetDisplay(EGL_PLATFORM_X11_KHR, xdpy);
    if (dpy == EGL_NO_DISPLAY)
        return false;
    XVisualInfo vi{};
    return ChooseConfig(dpy, 10, [&](EGLConfig c) {
               return X11VisualOf(xdpy, dpy, c, 30, &vi);
           }) != nullptr;
}

GLESDrawingPanel::GLESDrawingPanel(wxWindow* parent, int _width, int _height)
    : DrawingPanel(parent, _width, _height) {
    EsApiScope api;
    if (!CreateSurface()) {
        DestroySurface();
        init_failed_ = true;
        return;
    }

    const EGLint ctx_attribs[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    EGLContext ctx = eglCreateContext(static_cast<EGLDisplay>(egl_display_),
                                      static_cast<EGLConfig>(egl_config_),
                                      EGL_NO_CONTEXT, ctx_attribs);
    if (ctx == EGL_NO_CONTEXT) {
        wxLogDebug(wxT("GLES: no OpenGL ES 2 context (EGL error 0x%x)"),
                   static_cast<unsigned>(eglGetError()));
        DestroySurface();
        init_failed_ = true;
        return;
    }
    egl_ctx_ = ctx;
}

GLESDrawingPanel::~GLESDrawingPanel() {
    DestroySurface();
}

bool GLESDrawingPanel::CreateSurface() {
    GtkWidget* widget = GetHandle();
    if (!widget)
        return false;
    gtk_widget_realize(widget);
    GdkWindow* gwin = gtk_widget_get_window(widget);
    if (!gwin)
        return false;

#ifdef VBAM_GLES_WAYLAND_PANEL
    if (GDK_IS_WAYLAND_WINDOW(gwin))
        return CreateWaylandSurface();
#endif
    if (GDK_IS_X11_WINDOW(gwin))
        return CreateX11Surface();

    wxLogDebug(wxT("GLES: no native window for this GDK backend"));
    return false;
}

bool GLESDrawingPanel::CreateX11Surface() {
    GdkWindow* gwin = gtk_widget_get_window(GetHandle());
    Display* xdpy = GDK_WINDOW_XDISPLAY(gwin);
    const Window parent = GDK_WINDOW_XID(gwin);
    if (!xdpy || !parent)
        return false;

    EGLDisplay dpy = GetDisplay(EGL_PLATFORM_X11_KHR, xdpy);
    if (dpy == EGL_NO_DISPLAY)
        return false;
    egl_display_ = dpy;

    // 10 bits per colour on a depth-30 visual for deep color, else 8 on a
    // depth-24 one; failing that, whatever the screen has: one at depth 30 may
    // have no depth-24 visuals, and then only 10-bit configs, which is still
    // SDR. The panel is made again when the option changes.
    XVisualInfo vi{};
    EGLConfig cfg = nullptr;
    const bool want_deep = OPTION(kDispDeepColor) && hdr::DeepColor10Available();
    auto choose = [&](EGLint bits, int depth) {
        return ChooseConfig(dpy, bits, [&](EGLConfig c) {
            return X11VisualOf(xdpy, dpy, c, depth, &vi);
        });
    };
    if (want_deep && (cfg = choose(10, 30)))
        surface_10bit_ = deep_color_ = true;
    if (!cfg)
        cfg = choose(8, 24);
    if (!cfg && (cfg = choose(10, 30)))
        surface_10bit_ = true;
    if (!cfg)
        cfg = choose(8, 32);
    if (!cfg) {
        wxLogDebug(wxT("GLES: no OpenGL ES 2 config with an X visual"));
        return false;
    }
    egl_config_ = cfg;

    int w = 1, h = 1;
    widgets::GetRealPixelClientSize(this, &w, &h);
    w = std::max(w, 1);
    h = std::max(h, 1);

    // No events selected: pointer and key events go on to the panel's window.
    const Colormap cmap = XCreateColormap(xdpy, parent, vi.visual, AllocNone);
    XSetWindowAttributes swa{};
    swa.colormap = cmap;
    swa.background_pixel = 0;
    swa.border_pixel = 0;
    swa.event_mask = 0;
    const Window child = XCreateWindow(
        xdpy, parent, 0, 0, static_cast<unsigned>(w), static_cast<unsigned>(h), 0,
        vi.depth, InputOutput, vi.visual,
        CWColormap | CWBackPixel | CWBorderPixel | CWEventMask, &swa);
    if (!child) {
        XFreeColormap(xdpy, cmap);
        return false;
    }
    XMapWindow(xdpy, child);
    XFlush(xdpy);
    x_display_ = xdpy;
    x_window_ = child;
    x_colormap_ = cmap;
    surf_w_ = w;
    surf_h_ = h;

    EGLSurface surf = eglCreateWindowSurface(dpy, cfg, (EGLNativeWindowType)child, nullptr);
    if (surf == EGL_NO_SURFACE) {
        wxLogDebug(wxT("GLES: no X11 window surface (EGL error 0x%x)"),
                   static_cast<unsigned>(eglGetError()));
        return false;
    }
    egl_surface_ = surf;
    return true;
}

bool GLESDrawingPanel::CreateWaylandSurface() {
#ifdef VBAM_GLES_WAYLAND_PANEL
    GtkWidget* widget = GetHandle();
    GdkWindow* gwin = gtk_widget_get_window(widget);
    wl_display* dpy = gdk_wayland_display_get_wl_display(gtk_widget_get_display(widget));
    wl_surface* parent = gdk_wayland_window_get_wl_surface(gwin);
    if (!dpy || !parent)
        return false;

    // Our objects go on a queue of our own, so the frame callbacks we dispatch
    // never run GTK's handlers; GTK's main loop reads the socket for it.
    wl_event_queue* queue = wl_display_create_queue(dpy);
    wl_display_ = dpy;
    wl_queue_ = queue;
    WlGlobals g;
    wl_registry* reg = wl_display_get_registry(dpy);
    wl_proxy_set_queue(reinterpret_cast<wl_proxy*>(reg), queue);
    wl_registry_add_listener(reg, &kWlRegistryListener, &g);
    wl_display_roundtrip_queue(dpy, queue);
    wl_registry_destroy(reg);
    wl_compositor_ = g.comp;
    wl_subcompositor_ = g.subcomp;
    if (!g.comp || !g.subcomp)
        return false;
    wl_can_scale_ = g.comp_version >= 3;

    wl_surface* child = wl_compositor_create_surface(g.comp);
    if (!child)
        return false;
    wl_surface_ = child;
    wl_subsurface* sub = wl_subcompositor_get_subsurface(g.subcomp, child, parent);
    if (!sub)
        return false;
    wl_subsurface_ = sub;
    // Desynchronized, so our commits show without one of GTK's; no input region,
    // so GTK keeps the pointer and keyboard.
    wl_subsurface_set_desync(sub);
    wl_region* empty = wl_compositor_create_region(g.comp);
    wl_surface_set_input_region(child, empty);
    wl_region_destroy(empty);
    // The outputs it is shown on are where the window is (GameArea::
    // RecheckWindowDisplays()); their events come with our queue's dispatch.
    WaylandTrackSurfaceOutputs(child);

    EGLDisplay edpy = GetDisplay(EGL_PLATFORM_WAYLAND_KHR, dpy);
    if (edpy == EGL_NO_DISPLAY)
        return false;
    egl_display_ = edpy;

    // 10 bits per colour for HDR, else 8. The panel is made again when the
    // option changes.
    const bool want_hdr = hdr::HdrAvailable() && OPTION(kDispHDR);
    auto any = [](EGLConfig) { return true; };
    EGLConfig cfg = want_hdr ? ChooseConfig(edpy, 10, any) : nullptr;
    surface_10bit_ = cfg != nullptr;
    if (!cfg)
        cfg = ChooseConfig(edpy, 8, any);
    if (!cfg) {
        wxLogDebug(wxT("GLES: no OpenGL ES 2 config on Wayland"));
        return false;
    }
    egl_config_ = cfg;

    wl_scale_ = wl_can_scale_ ? std::max(gdk_window_get_scale_factor(gwin), 1) : 1;
    if (wl_can_scale_)
        wl_surface_set_buffer_scale(child, wl_scale_);
    int lw = 1, lh = 1;
    GetClientSize(&lw, &lh);
    surf_w_ = std::max(lw, 1) * wl_scale_;
    surf_h_ = std::max(lh, 1) * wl_scale_;
    wl_egl_window* win = wl_egl_window_create(child, surf_w_, surf_h_);
    if (!win)
        return false;
    wl_egl_window_ = win;
    SyncGeometry();

    // Without the color manager, the EGL extension makes the surface PQ.
    if (want_hdr && surface_10bit_ && !WaylandHdrPqSupported() &&
        HasEglExtension(edpy, "EGL_EXT_gl_colorspace_bt2020_pq")) {
        const EGLint attribs[] = {
            EGL_GL_COLORSPACE, EGL_GL_COLORSPACE_BT2020_PQ_EXT, EGL_NONE
        };
        EGLSurface surf = eglCreateWindowSurface(
            edpy, cfg, (EGLNativeWindowType)win, attribs);
        if (surf != EGL_NO_SURFACE) {
            egl_surface_ = surf;
            hdr_pq_surface_ = true;
            VbamSetEglHdrMetadata(edpy, surf);
            wxLogDebug(wxT("GLES HDR: made a BT.2020 PQ EGL surface."));
        }
    }
    if (!egl_surface_) {
        EGLSurface surf = eglCreateWindowSurface(edpy, cfg, (EGLNativeWindowType)win, nullptr);
        if (surf == EGL_NO_SURFACE) {
            wxLogDebug(wxT("GLES: no Wayland window surface (EGL error 0x%x)"),
                       static_cast<unsigned>(eglGetError()));
            return false;
        }
        egl_surface_ = surf;
    }
    wl_surface_commit(child);
    wl_display_flush(dpy);
    return true;
#else
    return false;
#endif
}

void GLESDrawingPanel::DestroySurface() {
    EsApiScope api;
    EGLDisplay dpy = static_cast<EGLDisplay>(egl_display_);
    if (dpy) {
        if (gl_ready_ && MakeCurrent())
            FreeGL();
        if (egl_ctx_ && eglGetCurrentContext() == static_cast<EGLContext>(egl_ctx_))
            eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (egl_surface_)
            eglDestroySurface(dpy, static_cast<EGLSurface>(egl_surface_));
        if (egl_ctx_)
            eglDestroyContext(dpy, static_cast<EGLContext>(egl_ctx_));
    }
    egl_surface_ = nullptr;
    egl_ctx_ = nullptr;
    egl_config_ = nullptr;
    egl_display_ = nullptr;

#ifdef VBAM_GLES_WAYLAND_PANEL
    if (wl_frame_cb_) {
        wl_callback_destroy(static_cast<wl_callback*>(wl_frame_cb_));
        wl_frame_cb_ = nullptr;
    }
    if (wl_egl_window_) {
        wl_egl_window_destroy(static_cast<wl_egl_window*>(wl_egl_window_));
        wl_egl_window_ = nullptr;
    }
    if (wl_surface_ && hdr_tagged_)
        WaylandClearWlSurfaceColor(static_cast<wl_surface*>(wl_surface_));
    hdr_tagged_ = false;
    if (wl_subsurface_) {
        wl_subsurface_destroy(static_cast<wl_subsurface*>(wl_subsurface_));
        wl_subsurface_ = nullptr;
    }
    if (wl_surface_) {
        WaylandUntrackSurfaceOutputs(static_cast<wl_surface*>(wl_surface_));
        wl_surface_destroy(static_cast<wl_surface*>(wl_surface_));
        wl_surface_ = nullptr;
    }
    if (wl_subcompositor_) {
        wl_subcompositor_destroy(static_cast<wl_subcompositor*>(wl_subcompositor_));
        wl_subcompositor_ = nullptr;
    }
    if (wl_compositor_) {
        wl_compositor_destroy(static_cast<wl_compositor*>(wl_compositor_));
        wl_compositor_ = nullptr;
    }
    if (wl_display_)
        wl_display_flush(static_cast<wl_display*>(wl_display_));
    if (wl_queue_) {
        wl_event_queue_destroy(static_cast<wl_event_queue*>(wl_queue_));
        wl_queue_ = nullptr;
    }
    wl_display_ = nullptr;
#endif

    if (x_display_) {
        Display* xdpy = static_cast<Display*>(x_display_);
        if (x_window_)
            XDestroyWindow(xdpy, x_window_);
        if (x_colormap_)
            XFreeColormap(xdpy, x_colormap_);
        XFlush(xdpy);
    }
    x_window_ = 0;
    x_colormap_ = 0;
    x_display_ = nullptr;
}

void GLESDrawingPanel::SyncGeometry() {
    int lw = 1, lh = 1;
    GetClientSize(&lw, &lh);
    lw = std::max(lw, 1);
    lh = std::max(lh, 1);

#ifdef VBAM_GLES_WAYLAND_PANEL
    if (wl_subsurface_) {
        GtkWidget* widget = GetHandle();
        GtkWidget* toplevel = gtk_widget_get_toplevel(widget);
        int x = 0, y = 0;
        gtk_widget_translate_coordinates(widget, toplevel, 0, 0, &x, &y);
        wl_subsurface_set_position(static_cast<wl_subsurface*>(wl_subsurface_), x, y);

        // The window may have moved to a monitor of another scale.
        if (wl_can_scale_) {
            const int scale =
                std::max(gdk_window_get_scale_factor(gtk_widget_get_window(widget)), 1);
            if (scale != wl_scale_) {
                wl_scale_ = scale;
                wl_surface_set_buffer_scale(static_cast<wl_surface*>(wl_surface_), scale);
            }
        }
        const int w = lw * wl_scale_, h = lh * wl_scale_;
        if (wl_egl_window_ && (w != surf_w_ || h != surf_h_)) {
            wl_egl_window_resize(static_cast<wl_egl_window*>(wl_egl_window_), w, h, 0, 0);
            surf_w_ = w;
            surf_h_ = h;
        }
        return;
    }
#endif

    if (x_window_) {
        int w = 1, h = 1;
        widgets::GetRealPixelClientSize(this, &w, &h);
        w = std::max(w, 1);
        h = std::max(h, 1);
        if (w != surf_w_ || h != surf_h_) {
            XResizeWindow(static_cast<Display*>(x_display_), x_window_,
                          static_cast<unsigned>(w), static_cast<unsigned>(h));
            surf_w_ = w;
            surf_h_ = h;
        }
    }
}

bool GLESDrawingPanel::ReadyForFrame() {
#ifdef VBAM_GLES_WAYLAND_PANEL
    if (!wl_surface_)
        return true;
    wl_display_dispatch_queue_pending(static_cast<wl_display*>(wl_display_),
                                      static_cast<wl_event_queue*>(wl_queue_));
    if (!wl_frame_cb_)
        return true;
    // The compositor sends no frame callbacks for a surface it does not show
    // (a minimized window, a display that is off). Draw now and then anyway, so
    // a frame is there when it shows it again.
    if (NowMs() - wl_frame_cb_time_ < 250)
        return false;
    wl_callback_destroy(static_cast<wl_callback*>(wl_frame_cb_));
    wl_frame_cb_ = nullptr;
#endif
    return true;
}

bool GLESDrawingPanel::MakeCurrent() {
    if (!egl_ctx_ || !egl_surface_)
        return false;
    EsApiScope api;
    EGLSurface surf = static_cast<EGLSurface>(egl_surface_);
    return eglMakeCurrent(static_cast<EGLDisplay>(egl_display_), surf, surf,
                          static_cast<EGLContext>(egl_ctx_)) == EGL_TRUE;
}

bool GLESDrawingPanel::InitGL() {
    const char* version = reinterpret_cast<const char*>(glGetString(GL_VERSION));
    if (!version || std::strncmp(version, "OpenGL ES", 9) != 0) {
        wxLogDebug(wxT("GLES: not an OpenGL ES context: %s"),
                   version ? wxString::FromUTF8(version) : wxString(wxT("(none)")));
        return false;
    }

    // "OpenGL ES N.M ...": the 10-bit format is core from ES 3.
    const char major = version[10];
    rgb10_sized_ = major >= '3' && major <= '9';
    const char* exts = reinterpret_cast<const char*>(glGetString(GL_EXTENSIONS));
    rgb10_textures_ = rgb10_sized_ ||
        (exts && std::strstr(exts, "GL_EXT_texture_type_2_10_10_10_REV"));

    prog_ = BuildProgram();
    if (!prog_)
        return false;

    pos_loc_ = glGetAttribLocation(prog_, "aPos");
    uv_loc_  = glGetAttribLocation(prog_, "aUV");
    tex_loc_ = glGetUniformLocation(prog_, "uTex");

    GLuint vbo = 0;
    glGenBuffers(1, &vbo);
    vbo_ = vbo;
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glBufferData(GL_ARRAY_BUFFER, sizeof(kQuad), kQuad, GL_STATIC_DRAW);

    const GLint filter = OPTION(kDispBilinear) ? GL_LINEAR : GL_NEAREST;
    GLuint tex = 0;
    glGenTextures(1, &tex);
    tex_ = tex;
    glBindTexture(GL_TEXTURE_2D, tex_);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
    // Required for a texture whose sides are not powers of two.
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);

    gl_ready_ = glGetError() == GL_NO_ERROR;
    return gl_ready_;
}

void GLESDrawingPanel::FreeGL() {
    if (tex_) {
        GLuint tex = tex_;
        glDeleteTextures(1, &tex);
    }
    if (vbo_) {
        GLuint vbo = vbo_;
        glDeleteBuffers(1, &vbo);
    }
    if (prog_)
        glDeleteProgram(prog_);
    tex_ = vbo_ = prog_ = 0;
    tex_w_ = tex_h_ = 0;
    tex_rgb10_ = false;
    gl_ready_ = false;
}

bool GLESDrawingPanel::SupportsHdr() const {
    // A 10-bit surface the compositor takes as BT.2020 PQ (Wayland only: X11
    // cannot signal it), and the 10-bit texture for the PQ frame.
    return surface_10bit_ && rgb10_textures_ && (hdr_tagged_ || hdr_pq_surface_);
}

void GLESDrawingPanel::DrawingPanelInit() {
    EsApiScope api;
    if (!egl_ctx_ || !MakeCurrent()) {
        init_failed_ = true;
        return;
    }

    if (!InitGL()) {
        FreeGL();
        init_failed_ = true;
        return;
    }

    // On Wayland, frames are paced by the frame callbacks (ReadyForFrame()), so
    // eglSwapBuffers() must not wait for one of its own.
    eglSwapInterval(static_cast<EGLDisplay>(egl_display_),
                    wl_surface_ ? 0 : (OPTION(kPrefVsync) ? 1 : 0));

#ifdef VBAM_GLES_WAYLAND_PANEL
    // Tag the surface BT.2020 PQ before the base init latches the encoding
    // from SupportsHdr(); untag it if HDR is not used after all.
    if (wl_surface_ && surface_10bit_ && rgb10_textures_ && !hdr_pq_surface_ &&
        hdr::HdrAvailable() && OPTION(kDispHDR)) {
        hdr_tagged_ = WaylandSetWlSurfaceHdrPq(
            static_cast<wl_surface*>(wl_surface_),
            static_cast<float>(OPTION(kDispHDRReferenceWhite)),
            static_cast<float>(OPTION(kDispHDRPeakBrightness)));
        if (hdr_tagged_)
            wxLogDebug(wxT("GLES HDR: tagged surface BT.2020 PQ via wp_color_manager_v1."));
    }
#endif

    DrawingPanelBase::DrawingPanelInit();

#ifdef VBAM_GLES_WAYLAND_PANEL
    if (hdr_tagged_ && !HdrActive()) {
        WaylandClearWlSurfaceColor(static_cast<wl_surface*>(wl_surface_));
        hdr_tagged_ = false;
    }
#endif
}

void GLESDrawingPanel::OnSize(wxSizeEvent& ev) {
    SyncGeometry();
    ev.Skip();
}

void GLESDrawingPanel::PaintEv(wxPaintEvent& ev) {
    (void)ev;
    // Acknowledge the paint; everything is drawn through OpenGL ES, on a
    // window over the panel's.
    wxPaintDC dc(GetWindow());
    DrawArea(dc);
}

void GLESDrawingPanel::DrawArea(wxWindowDC& dc) {
    (void)dc;
    EsApiScope api;

    if (init_failed_)
        return;
    if (!did_init) {
        DrawingPanelInit();
        if (!did_init)
            return;
    }
    if (!ReadyForFrame())
        return;
    SyncGeometry();
    if (!MakeCurrent())
        return;

    const bool hdr = HdrActive() && panel_color_depth_ == 32 && rgb10_textures_;

    glViewport(0, 0, std::max(surf_w_, 1), std::max(surf_h_, 1));
    glClear(GL_COLOR_BUFFER_BIT);

    // Uploads a frame into the texture, reallocating it when its size or
    // format changes.
    auto upload = [this](int w, int h, bool rgb10, const void* pixels) {
        const GLenum fmt = rgb10 ? GL_RGBA : GL_RGB;
        const GLenum type = rgb10 ? GL_UNSIGNED_INT_2_10_10_10_REV : GL_UNSIGNED_BYTE;
        glBindTexture(GL_TEXTURE_2D, tex_);
        // wxImage rows are packed RGB, with no padding; the PQ frame is packed
        // 32-bit pixels.
        glPixelStorei(GL_UNPACK_ALIGNMENT, rgb10 ? 4 : 1);
        if (w != tex_w_ || h != tex_h_ || rgb10 != tex_rgb10_) {
            const GLint ifmt = !rgb10 ? GL_RGB : rgb10_sized_ ? GL_RGB10_A2 : GL_RGBA;
            glTexImage2D(GL_TEXTURE_2D, 0, ifmt, w, h, 0, fmt, type, pixels);
            tex_w_ = w;
            tex_h_ = h;
            tex_rgb10_ = rgb10;
        } else {
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, fmt, type, pixels);
        }
    };

    bool have_frame = false;
    if (todraw && hdr) {
        // Re-encode the RGBA8 frame to 10-bit BT.2020 PQ, as the desktop
        // OpenGL panel does: 32-bit rows of (width + 1) * scale pixels, after
        // one row of border.
        const int rowlen = static_cast<int>(std::ceil((width + 1) * scale));
        const int tex_w = static_cast<int>(std::ceil(width * scale));
        const int tex_h = static_cast<int>(std::ceil(height * scale));
        int bpp = 0;
        const uint8_t* enc =
            EncodeHdr(todraw + rowlen * 4, rowlen * 4, tex_w, tex_h, &bpp);
        if (enc && bpp == 4) {
            upload(tex_w, tex_h, true, enc);
            have_frame = true;
        }
    } else if (todraw) {
        wxImage* im = BuildImage();
        if (im && im->IsOk()) {
            upload(im->GetWidth(), im->GetHeight(), false, im->GetData());
            have_frame = true;
        }
        delete im;
    }

    if (have_frame) {
        glUseProgram(prog_);
        glBindBuffer(GL_ARRAY_BUFFER, vbo_);
        glEnableVertexAttribArray(pos_loc_);
        glVertexAttribPointer(pos_loc_, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(GLfloat),
                              reinterpret_cast<const void*>(0));
        glEnableVertexAttribArray(uv_loc_);
        glVertexAttribPointer(uv_loc_, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(GLfloat),
                              reinterpret_cast<const void*>(2 * sizeof(GLfloat)));
        glActiveTexture(GL_TEXTURE0);
        glUniform1i(tex_loc_, 0);

        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

        glDisableVertexAttribArray(pos_loc_);
        glDisableVertexAttribArray(uv_loc_);
    }

#ifdef VBAM_GLES_WAYLAND_PANEL
    // Ask to be told when the compositor wants the next frame; the swap
    // commits the request with the frame.
    if (wl_surface_) {
        wl_callback* cb = wl_surface_frame(static_cast<wl_surface*>(wl_surface_));
        wl_callback_add_listener(cb, &kFrameListener, this);
        wl_frame_cb_ = cb;
        wl_frame_cb_time_ = NowMs();
    }
#endif
    eglSwapBuffers(static_cast<EGLDisplay>(egl_display_),
                   static_cast<EGLSurface>(egl_surface_));
}
