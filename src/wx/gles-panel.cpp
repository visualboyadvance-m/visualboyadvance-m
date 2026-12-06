// The OpenGL ES 2 renderer outside Android: a wxGLCanvas with an OpenGL ES 2
// context, for systems whose GPU drivers have OpenGL ES and no desktop OpenGL,
// such as ARM boards like the Raspberry Pi (ENABLE_GLES, on by default on ARM
// Linux). The desktop OpenGL panel is fixed-function OpenGL (display lists,
// glBegin()), which OpenGL ES 2 does not have, so this one draws the frame
// DrawingPanelBase::BuildImage() makes, 24-bit RGB, as a texture on a quad
// through a minimal shader, like the Android panel's QOpenGLWidget
// (widgets/android-gl.cpp).
//
// Where wx's canvas uses EGL (wx built with wxUSE_GLCANVAS_EGL, on X11 and
// Wayland alike), this panel makes the context itself with EGL: wx 3.2's
// wxGLContextAttrs::ES2() puts EGL_RENDERABLE_TYPE, a config attribute, in the
// context's attributes, and its canvas binds EGL_OPENGL_API, so it cannot make
// an ES context there. The panel asks for an ES2-renderable config instead and
// binds EGL_OPENGL_ES_API around its own EGL calls, putting back the API that
// was bound, which the desktop OpenGL panel relies on. Elsewhere wx makes the
// context with GLX's ES2 profile (GLX_EXT_create_context_es2_profile, which
// Mesa has). A context that cannot be made, or a shader that does not build,
// marks the panel as failed and GameArea falls back to the next renderer.
//
// HDR is presented as the desktop OpenGL panel presents it on Wayland with
// EGL: the frame is re-encoded to 10-bit BT.2020 PQ (EncodeHdr()) and drawn on
// a 10-bit surface that is tagged BT.2020 PQ through wp_color_manager_v1, or
// failing that, made with EGL_EXT_gl_colorspace_bt2020_pq; SupportsHdr() is
// true only when one of the two is there. The 10-bit texture needs OpenGL ES 3
// or GL_EXT_texture_type_2_10_10_10_REV, which Mesa gives an ES 2 request.

#include "wx/wxvbam.h"

#include <algorithm>
#include <cmath>
#include <cstring>

// drawing.h declares the X11 and Wayland panels too, so it needs their headers
// first, as in panel.cpp.
#ifdef __WXGTK__
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#ifndef Status
#define Status int
#endif
#include <gdk/gdkx.h>
#ifndef NO_WAYLAND
#include <gdk/gdkwayland.h>
#include <wayland-client.h>
#endif
#include <gtk/gtk.h>
#endif

#if defined(HAVE_EGL)
#include <EGL/egl.h>
#include <EGL/eglext.h>
#endif

#include <GLES2/gl2.h>

// The 10-bit texture format, from OpenGL ES 3 (sized) or
// GL_EXT_texture_type_2_10_10_10_REV on ES 2 (the type alone).
#ifndef GL_RGB10_A2
#define GL_RGB10_A2 0x8059
#endif
#ifndef GL_UNSIGNED_INT_2_10_10_10_REV
#define GL_UNSIGNED_INT_2_10_10_10_REV 0x8368
#endif

#include "wx/config/option-proxy.h"
#include "wx/drawing.h"
#include "wx/widgets/dpi-support.h"

// GLX, for the swap interval of a context wx made with it.
#if !defined(NO_OGL) && defined(__WXGTK__) && !wxUSE_GLCANVAS_EGL
#include <GL/glx.h>
#define VBAM_GLES_GLX 1
#endif

// wx's canvas is an EGL one: the panel makes its ES context with EGL.
#if defined(HAVE_EGL) && defined(wxUSE_GLCANVAS_EGL) && wxUSE_GLCANVAS_EGL
#define VBAM_GLES_EGL_CANVAS 1
#endif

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

// The whole canvas: GameArea already sizes the panel to the picture's aspect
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

// Vsync on the current context, through whichever of EGL and GLX made it.
// (wx has wxGLCanvas::SetSwapInterval() only from 3.3.)
void SetSwapInterval(int interval) {
#if defined(HAVE_EGL)
    if (eglGetCurrentContext() != EGL_NO_CONTEXT) {
        eglSwapInterval(eglGetCurrentDisplay(), interval);
        return;
    }
#endif
#if defined(VBAM_GLES_GLX)
    typedef void (*SwapIntervalExt)(Display*, GLXDrawable, int);
    typedef int (*SwapIntervalMesa)(unsigned int);

    Display* dpy = glXGetCurrentDisplay();
    const GLXDrawable drawable = glXGetCurrentDrawable();
    if (!dpy || !drawable)
        return;

    const char* exts = glXQueryExtensionsString(dpy, DefaultScreen(dpy));
    if (exts && std::strstr(exts, "GLX_EXT_swap_control")) {
        auto fn = reinterpret_cast<SwapIntervalExt>(
            glXGetProcAddressARB(reinterpret_cast<const GLubyte*>("glXSwapIntervalEXT")));
        if (fn) {
            fn(dpy, drawable, interval);
            return;
        }
    }
    if (exts && std::strstr(exts, "GLX_MESA_swap_control")) {
        auto fn = reinterpret_cast<SwapIntervalMesa>(
            glXGetProcAddressARB(reinterpret_cast<const GLubyte*>("glXSwapIntervalMESA")));
        if (fn)
            fn(static_cast<unsigned int>(interval));
    }
#else
    (void)interval;
#endif
}

// Binds EGL_OPENGL_ES_API for its scope, for the panel's EGL context, and puts
// back the API bound before: eglMakeCurrent(), eglSwapBuffers() and
// eglSwapInterval() go by the context current for the bound API.
class EsApiScope {
public:
#ifdef VBAM_GLES_EGL_CANVAS
    EsApiScope() : saved_(eglQueryAPI()) {
        if (saved_ != EGL_OPENGL_ES_API)
            eglBindAPI(EGL_OPENGL_ES_API);
    }
    ~EsApiScope() {
        if (saved_ != EGL_OPENGL_ES_API && saved_ != EGL_NONE)
            eglBindAPI(saved_);
    }

private:
    EGLenum saved_;
#else
    // Nothing to bind; user-provided so that an unused scope does not warn.
    EsApiScope() {}
    ~EsApiScope() {}
#endif
};

// An ES2-renderable config on an EGL canvas (see the top of the file). A
// 10-bit surface only where HDR can be presented (Wayland with EGL) and is
// asked for, as the desktop OpenGL panel does, leaving the 8-bit path alone.
wxGLAttributes CanvasAttributes() {
    wxGLAttributes attrs;
    attrs.PlatformDefaults().RGBA().DoubleBuffer();
#ifdef VBAM_GLES_EGL_CANVAS
    attrs.AddAttribBits(EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT);
#endif
#ifdef HAVE_WAYLAND_EGL
    if (hdr::HdrAvailable() && OPTION(kDispHDR) && IsWayland())
        attrs.MinRGBA(10, 10, 10, 2);
#endif
    attrs.EndList();
    return attrs;
}

#ifdef VBAM_GLES_EGL_CANVAS
// wxGLCanvasEGL::GetEGLConfig() returns EGLConfig* on wx 3.2 but EGLConfig on
// wx 3.3; normalize both to a single EGLConfig value.
inline EGLConfig VbamEglConfig(EGLConfig* c) { return c ? *c : nullptr; }
inline EGLConfig VbamEglConfig(EGLConfig c) { return c; }
#endif

}  // namespace

GLESDrawingPanel::GLESDrawingPanel(wxWindow* parent, int _width, int _height)
    : DrawingPanelBase(_width, _height),
      wxGLCanvas(parent, CanvasAttributes(), wxID_ANY, wxPoint(0, 0),
                 parent->GetClientSize(), wxFULL_REPAINT_ON_RESIZE | wxWANTS_CHARS) {
    widgets::RequestHighResolutionOpenGlSurfaceForWindow(this);

#ifdef VBAM_GLES_EGL_CANVAS
    EGLDisplay dpy = GetEGLDisplay();
    EGLConfig cfg = VbamEglConfig(GetEGLConfig());
    if (dpy != EGL_NO_DISPLAY && cfg) {
        EsApiScope api;
        const EGLint ctx_attribs[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
        EGLContext ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctx_attribs);
        if (ctx != EGL_NO_CONTEXT)
            egl_ctx_ = ctx;
    }
    if (!egl_ctx_) {
        wxLogDebug(wxT("GLES: no OpenGL ES 2 context (EGL error 0x%x)"),
                   static_cast<unsigned>(eglGetError()));
        init_failed_ = true;
    }
#else
    wxGLContextAttrs ctx_attrs;
    ctx_attrs.PlatformDefaults().ES2().MajorVersion(2).MinorVersion(0).EndList();
    ctx_ = new wxGLContext(this, nullptr, &ctx_attrs);

    if (!ctx_->IsOK()) {
        wxLogDebug(wxT("GLES: no OpenGL ES 2 context"));
        delete ctx_;
        ctx_ = nullptr;
        init_failed_ = true;
    }
#endif
}

GLESDrawingPanel::~GLESDrawingPanel() {
    EsApiScope api;
    DestroyHdrSurface();
    if (gl_ready_ && MakeCurrent())
        FreeGL();
#ifdef VBAM_GLES_EGL_CANVAS
    if (egl_ctx_) {
        EGLDisplay dpy = GetEGLDisplay();
        if (eglGetCurrentContext() == static_cast<EGLContext>(egl_ctx_))
            eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        eglDestroyContext(dpy, static_cast<EGLContext>(egl_ctx_));
        egl_ctx_ = nullptr;
    }
#endif
    delete ctx_;
    ctx_ = nullptr;
}

bool GLESDrawingPanel::HasContext() const {
    return ctx_ || egl_ctx_;
}

bool GLESDrawingPanel::MakeCurrent() {
#ifdef VBAM_GLES_EGL_CANVAS
    // The canvas has no surface until GTK realizes it.
    EGLSurface surf = GetEGLSurface();
    if (!egl_ctx_ || !surf)
        return false;
    EsApiScope api;
    return eglMakeCurrent(GetEGLDisplay(), surf, surf,
                          static_cast<EGLContext>(egl_ctx_)) == EGL_TRUE;
#else
    return ctx_ && SetCurrent(*ctx_);
#endif
}

bool GLESDrawingPanel::InitGL() {
    // Only an OpenGL ES context runs these shaders; a desktop context given in
    // its place (GLX without the ES2 profile ignores the request) would not.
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
    // As the desktop OpenGL panel: HDR needs the compositor to take BT.2020 PQ,
    // through wp_color_manager_v1 or the EGL colorspace extension, which only
    // Wayland has (X11/GLX cannot signal it). The PQ frame also needs the
    // 10-bit texture, known once the context is made (InitGL()).
#ifdef HAVE_WAYLAND_EGL
    return rgb10_textures_ && IsWayland() &&
           (WaylandHdrPqSupported() || HdrEglColorspaceAvailable());
#else
    return false;
#endif
}

bool GLESDrawingPanel::HdrEglColorspaceAvailable() const {
#ifdef HAVE_WAYLAND_EGL
    EGLDisplay dpy = GetEGLDisplay();
    if (dpy == EGL_NO_DISPLAY)
        return false;
    const char* exts = eglQueryString(dpy, EGL_EXTENSIONS);
    return exts && std::strstr(exts, "EGL_EXT_gl_colorspace_bt2020_pq");
#else
    return false;
#endif
}

void GLESDrawingPanel::SetupHdrSurface() {
    DestroyHdrSurface();

#ifdef HAVE_WAYLAND_EGL
    if (!HdrActive() || !IsWayland())
        return;

    // Preferred, driver-independent path: draw the PQ frame on wx's own EGL
    // surface and tag it BT.2020 PQ through wp_color_manager_v1;
    // hdr_egl_surface_ stays null and DrawArea() presents with SwapBuffers().
    if (WaylandHdrPqSupported()) {
        if (WaylandSetSurfaceHdrPq(this,
                static_cast<float>(OPTION(kDispHDRReferenceWhite)),
                static_cast<float>(OPTION(kDispHDRPeakBrightness)))) {
            wxLogDebug(wxT("GLES HDR: tagged surface BT.2020 PQ via wp_color_manager_v1."));
            return;
        }
        // Tagging failed unexpectedly; fall through to the EGL extension path.
    }

    EGLDisplay dpy = GetEGLDisplay();
    EGLConfig cfg = VbamEglConfig(GetEGLConfig());
    if (dpy == EGL_NO_DISPLAY || !cfg || !m_wlEGLWindow) {
        wxLogDebug(wxT("GLES HDR: no EGL display/config/window; falling back to SDR."));
        hdr_encoding_ = hdr::Encoding::kNone;
        return;
    }

    // Already vetted by SupportsHdr(); a defensive guard.
    if (!HdrEglColorspaceAvailable()) {
        wxLogDebug(wxT("GLES HDR: EGL_EXT_gl_colorspace_bt2020_pq unavailable; "
                       "falling back to SDR."));
        hdr_encoding_ = hdr::Encoding::kNone;
        return;
    }

    const EGLint attribs[] = {
        EGL_GL_COLORSPACE, EGL_GL_COLORSPACE_BT2020_PQ_EXT, EGL_NONE
    };
    EGLSurface surf = eglCreateWindowSurface(
        dpy, cfg, reinterpret_cast<EGLNativeWindowType>(m_wlEGLWindow), attribs);
    if (surf == EGL_NO_SURFACE) {
        wxLogError(_("HDR: failed to create BT.2020 PQ surface; "
                     "falling back to SDR."));
        hdr_encoding_ = hdr::Encoding::kNone;
        return;
    }
    hdr_egl_surface_ = surf;
    wxLogDebug(wxT("GLES HDR: created BT.2020 PQ EGL surface."));

    VbamSetEglHdrMetadata(dpy, surf);
#endif
}

void GLESDrawingPanel::DestroyHdrSurface() {
#ifdef HAVE_WAYLAND_EGL
    // Drop any wp_color_manager_v1 tag on our wl_surface (no-op if untagged).
    WaylandClearSurfaceColor(this);

    if (hdr_egl_surface_) {
        EGLDisplay dpy = GetEGLDisplay();
        if (dpy != EGL_NO_DISPLAY)
            eglDestroySurface(dpy, static_cast<EGLSurface>(hdr_egl_surface_));
    }
#endif
    hdr_egl_surface_ = nullptr;
}

void GLESDrawingPanel::DrawingPanelInit() {
    EsApiScope api;
    if (!HasContext()) {
        init_failed_ = true;
        return;
    }

    if (!MakeCurrent()) {
        // A GTK window has nothing to draw on until it is realized; the
        // next paint tries again. Shown and still refused is a failure.
        if (IsShownOnScreen())
            init_failed_ = true;
        return;
    }

    if (!InitGL()) {
        FreeGL();
        init_failed_ = true;
        return;
    }

    SetSwapInterval(OPTION(kPrefVsync) ? 1 : 0);

    // Latches the HDR encoding from SupportsHdr(), which needs InitGL()'s
    // texture check; the PQ surface follows from it.
    DrawingPanelBase::DrawingPanelInit();
    SetupHdrSurface();
}

void GLESDrawingPanel::OnSize(wxSizeEvent& ev) {
    // The viewport is set from the canvas size on every draw.
    Refresh();
    ev.Skip();
}

void GLESDrawingPanel::PaintEv(wxPaintEvent& ev) {
    (void)ev;
    // Acknowledge the paint; everything is drawn through OpenGL ES.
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
    if (!MakeCurrent())
        return;

    // HDR draws the 10-bit PQ frame either on wx's surface, tagged BT.2020 PQ,
    // or on the PQ surface of the EGL extension (hdr_egl_surface_), made
    // current here with the same context, so the GL objects carry over.
    const bool hdr = HdrActive() && panel_color_depth_ == 32 && rgb10_textures_;
    [[maybe_unused]] const bool hdr_egl = hdr && hdr_egl_surface_;
#ifdef HAVE_WAYLAND_EGL
    if (hdr_egl)
        eglMakeCurrent(GetEGLDisplay(), static_cast<EGLSurface>(hdr_egl_surface_),
                       static_cast<EGLSurface>(hdr_egl_surface_),
                       static_cast<EGLContext>(egl_ctx_));
#endif

    int view_w = 0, view_h = 0;
    widgets::GetRealPixelClientSize(this, &view_w, &view_h);
    glViewport(0, 0, std::max(view_w, 1), std::max(view_h, 1));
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

#ifdef HAVE_WAYLAND_EGL
    if (hdr_egl) {
        eglSwapBuffers(GetEGLDisplay(), static_cast<EGLSurface>(hdr_egl_surface_));
        return;
    }
#endif
    SwapBuffers();
}
