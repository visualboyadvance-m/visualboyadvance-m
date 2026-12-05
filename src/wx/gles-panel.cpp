// The OpenGL ES 2 renderer outside Android: a wxGLCanvas with an OpenGL ES 2
// context, for systems whose GPU drivers have OpenGL ES and no desktop OpenGL,
// such as ARM boards like the Raspberry Pi (ENABLE_GLES, on by default on ARM
// Linux). The desktop OpenGL panel is fixed-function OpenGL (display lists,
// glBegin()), which OpenGL ES 2 does not have, so this one draws the frame
// DrawingPanelBase::BuildImage() makes, 24-bit RGB, as a texture on a quad
// through a minimal shader, like the Android panel's QOpenGLWidget
// (widgets/android-gl.cpp).
//
// wx makes the context: with EGL where wx's canvas uses it (wx 3.2 built with
// wxUSE_GLCANVAS_EGL, and Wayland), else with GLX's ES2 profile
// (GLX_EXT_create_context_es2_profile, which Mesa has). A context it cannot
// make, or a shader that does not build, marks the panel as failed and
// GameArea falls back to the next renderer.

#include "wx/wxvbam.h"

#include <algorithm>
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
#endif

#include <GLES2/gl2.h>

#include "wx/config/option-proxy.h"
#include "wx/drawing.h"
#include "wx/widgets/dpi-support.h"

// GLX, for the swap interval of a context wx made with it.
#if !defined(NO_OGL) && defined(__WXGTK__) && !wxUSE_GLCANVAS_EGL
#include <GL/glx.h>
#define VBAM_GLES_GLX 1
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

wxGLAttributes CanvasAttributes() {
    wxGLAttributes attrs;
    attrs.PlatformDefaults().RGBA().DoubleBuffer().EndList();
    return attrs;
}

}  // namespace

GLESDrawingPanel::GLESDrawingPanel(wxWindow* parent, int _width, int _height)
    : DrawingPanelBase(_width, _height),
      wxGLCanvas(parent, CanvasAttributes(), wxID_ANY, wxPoint(0, 0),
                 parent->GetClientSize(), wxFULL_REPAINT_ON_RESIZE | wxWANTS_CHARS) {
    widgets::RequestHighResolutionOpenGlSurfaceForWindow(this);

    wxGLContextAttrs ctx_attrs;
    ctx_attrs.PlatformDefaults().ES2().MajorVersion(2).MinorVersion(0).EndList();
    ctx_ = new wxGLContext(this, nullptr, &ctx_attrs);

    if (!ctx_->IsOK()) {
        wxLogDebug(wxT("GLES: no OpenGL ES 2 context"));
        delete ctx_;
        ctx_ = nullptr;
        init_failed_ = true;
    }
}

GLESDrawingPanel::~GLESDrawingPanel() {
    if (ctx_) {
        if (gl_ready_ && SetCurrent(*ctx_))
            FreeGL();
        delete ctx_;
        ctx_ = nullptr;
    }
}

bool GLESDrawingPanel::MakeCurrent() {
    return ctx_ && SetCurrent(*ctx_);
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
    gl_ready_ = false;
}

void GLESDrawingPanel::DrawingPanelInit() {
    if (!ctx_) {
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

    DrawingPanelBase::DrawingPanelInit();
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

    if (init_failed_)
        return;
    if (!did_init) {
        DrawingPanelInit();
        if (!did_init)
            return;
    }
    if (!MakeCurrent())
        return;

    int view_w = 0, view_h = 0;
    widgets::GetRealPixelClientSize(this, &view_w, &view_h);
    glViewport(0, 0, std::max(view_w, 1), std::max(view_h, 1));
    glClear(GL_COLOR_BUFFER_BIT);

    if (todraw) {
        wxImage* im = BuildImage();

        if (im && im->IsOk()) {
            const int w = im->GetWidth();
            const int h = im->GetHeight();

            glBindTexture(GL_TEXTURE_2D, tex_);
            // wxImage rows are packed RGB, with no padding.
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            if (w != tex_w_ || h != tex_h_) {
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, w, h, 0, GL_RGB,
                             GL_UNSIGNED_BYTE, im->GetData());
                tex_w_ = w;
                tex_h_ = h;
            } else {
                glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGB,
                                GL_UNSIGNED_BYTE, im->GetData());
            }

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

        delete im;
    }

    SwapBuffers();
}
