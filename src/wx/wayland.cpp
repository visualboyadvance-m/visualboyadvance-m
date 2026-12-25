#include "wx/wayland.h"

#ifdef HAVE_WAYLAND_SUPPORT
#include <gdk/gdkwayland.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <vector>
#include <iterator>
#include <string>

bool IsWayland() {
    return GDK_IS_WAYLAND_DISPLAY(gdk_display_get_default());
}

bool KdeHdrDisabled() {
    // Only meaningful for a KDE/Plasma (KWin) Wayland session.
    if (!IsWayland())
        return false;
    const char* desktop = std::getenv("XDG_CURRENT_DESKTOP");
    const bool kde = (desktop && std::strstr(desktop, "KDE")) ||
                     std::getenv("KDE_FULL_SESSION");
    if (!kde)
        return false;

    // KWin records each output's HDR toggle in kwinoutputconfig.json as
    // "highDynamicRange": true/false. WaylandHdrPqSupported() only tells us the
    // compositor *can* do PQ (always true on KWin); this tells us whether the
    // display is actually in HDR mode right now. Reading the saved config is
    // simpler and more reliable than the async color-management surface feedback.
    std::string path;
    const char* xdg = std::getenv("XDG_CONFIG_HOME");
    if (xdg && *xdg)
        path = std::string(xdg) + "/kwinoutputconfig.json";
    else if (const char* home = std::getenv("HOME"))
        path = std::string(home) + "/.config/kwinoutputconfig.json";
    else
        return false;

    std::ifstream f(path);
    if (!f)
        return false;  // can't tell -> don't suppress HDR
    const std::string s((std::istreambuf_iterator<char>(f)),
                        std::istreambuf_iterator<char>());

    // HDR is "off" only if the key is present and every occurrence is false. If
    // any output has it true (or the key is absent / unreadable), don't suppress.
    const std::string key = "\"highDynamicRange\"";
    bool any_key = false, any_on = false;
    for (size_t pos = 0; (pos = s.find(key, pos)) != std::string::npos;) {
        any_key = true;
        size_t colon = s.find(':', pos + key.size());
        if (colon == std::string::npos)
            break;
        size_t v = s.find_first_not_of(" \t\r\n", colon + 1);
        if (v != std::string::npos && s.compare(v, 4, "true") == 0)
            any_on = true;
        pos = colon + 1;
    }
    return any_key && !any_on;
}

namespace {

// The outputs each tracked surface is on, in the order it entered them.
std::map<wl_surface*, std::vector<wl_output*>>& TrackedSurfaces() {
    static std::map<wl_surface*, std::vector<wl_output*>> m;
    return m;
}

void (*g_outputs_changed)() = nullptr;

void SurfaceEnter(void*, wl_surface* surface, wl_output* output) {
    auto it = TrackedSurfaces().find(surface);
    if (it == TrackedSurfaces().end())
        return;
    if (std::find(it->second.begin(), it->second.end(), output) == it->second.end())
        it->second.push_back(output);
    if (g_outputs_changed)
        g_outputs_changed();
}

void SurfaceLeave(void*, wl_surface* surface, wl_output* output) {
    auto it = TrackedSurfaces().find(surface);
    if (it == TrackedSurfaces().end())
        return;
    it->second.erase(std::remove(it->second.begin(), it->second.end(), output),
                     it->second.end());
    if (g_outputs_changed)
        g_outputs_changed();
}

// The renderers bind wl_compositor at version 1, so their surfaces only ever get
// enter and leave; the rest stays null.
const wl_surface_listener kSurfaceListener = [] {
    wl_surface_listener l = {};
    l.enter = SurfaceEnter;
    l.leave = SurfaceLeave;
    return l;
}();

}  // namespace

void WaylandTrackSurfaceOutputs(wl_surface* surface) {
    if (!surface || TrackedSurfaces().count(surface))
        return;
    TrackedSurfaces()[surface];
    wl_surface_add_listener(surface, &kSurfaceListener, nullptr);
}

void WaylandUntrackSurfaceOutputs(wl_surface* surface) {
    if (TrackedSurfaces().erase(surface) && g_outputs_changed)
        g_outputs_changed();
}

void WaylandSetOutputsChangedHandler(void (*handler)()) {
    g_outputs_changed = handler;
}

// The outputs the tracked surfaces are on, every one once.
static std::vector<wl_output*> TrackedOutputs() {
    std::vector<wl_output*> outputs;
    for (const auto& entry : TrackedSurfaces()) {
        for (wl_output* output : entry.second) {
            if (std::find(outputs.begin(), outputs.end(), output) == outputs.end())
                outputs.push_back(output);
        }
    }
    return outputs;
}
#endif // HAVE_WAYLAND_SUPPORT

#ifdef WAYLAND_MOVE_SUBSURFACE_BACKPORT
#include <wayland-egl.h>
#include <wx/glcanvas.h>
#include <wx/utils.h>

wl_subsurface* wxGLCanvasEGL::* private_ptr;

template <auto Ptr>
struct accessor {
    static int force_init;
};

template <auto Ptr>
int accessor<Ptr>::force_init = ((private_ptr = Ptr), 0);

template struct accessor<&wxGLCanvasEGL::m_wlSubsurface>;

void MoveWaylandSubsurface(wxGLCanvasEGL* win)
{
    if (!IsWayland()) return;

    // Check for 3.2.2 at runtime as well, because an app may have been
    // compiled against 3.2.0 or 3.2.1 but running with 3.2.2 after a distro
    // upgrade.
    auto&& wxver = wxGetLibraryVersionInfo();
    int &&major = wxver.GetMajor(), &&minor = wxver.GetMinor(), &&micro = wxver.GetMicro();

    if (!(major > 3 || (major == 3 && (minor > 2 || (minor == 2 && micro >= 2))))) {
        int x, y;
        gdk_window_get_origin(win->GTKGetDrawingWindow(), &x, &y);
        wl_subsurface_set_position(win->*private_ptr, x, y);
    }
}
#endif // WAYLAND_MOVE_SUBSURFACE_BACKPORT

#ifdef HAVE_WAYLAND_CM
#include <algorithm>
#include <cstring>
#include <map>
#include <unistd.h>

#include <wayland-client.h>
#include <gdk/gdkwayland.h>
#ifdef HAVE_WAYLAND_EGL
#include <wx/glcanvas.h>
#endif

#include "color-management-v1-client-protocol.h"

// HDR (BT.2020 PQ) presentation for the OpenGL/EGL renderer via the compositor
// color-management protocol. Mesa does not expose
// EGL_EXT_gl_colorspace_bt2020_pq, so instead of asking EGL for a PQ surface we
// render PQ-encoded 10-bit content into the ordinary EGL surface and tag that
// surface's wl_surface as BT.2020 PQ through wp_color_manager_v1. The compositor
// (e.g. KWin) then treats the buffer as HDR.

namespace {

// One shared color manager for the process, bound on its own event queue so our
// roundtrips never dispatch (and reenter) GTK's default-queue handlers.
struct ColorManager {
    wl_display*          display   = nullptr;
    wl_event_queue*      queue     = nullptr;
    wp_color_manager_v1* manager   = nullptr;
    bool probed           = false;  // enumeration roundtrip completed
    bool feat_parametric  = false;
    bool feat_mastering   = false;  // set_mastering_display_primaries / luminance
    bool tf_pq            = false;
    bool prim_bt2020      = false;
};

ColorManager& Cm() { static ColorManager cm; return cm; }

void CmIntent (void*, wp_color_manager_v1*, uint32_t) {}
void CmFeature(void* d, wp_color_manager_v1*, uint32_t feature) {
    auto* cm = static_cast<ColorManager*>(d);
    if (feature == WP_COLOR_MANAGER_V1_FEATURE_PARAMETRIC)
        cm->feat_parametric = true;
    else if (feature == WP_COLOR_MANAGER_V1_FEATURE_SET_MASTERING_DISPLAY_PRIMARIES)
        cm->feat_mastering = true;
}
void CmTfNamed(void* d, wp_color_manager_v1*, uint32_t tf) {
    if (tf == WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_ST2084_PQ)
        static_cast<ColorManager*>(d)->tf_pq = true;
}
void CmPrimariesNamed(void* d, wp_color_manager_v1*, uint32_t primaries) {
    if (primaries == WP_COLOR_MANAGER_V1_PRIMARIES_BT2020)
        static_cast<ColorManager*>(d)->prim_bt2020 = true;
}
void CmDone(void*, wp_color_manager_v1*) {}

const wp_color_manager_v1_listener kCmListener = {
    CmIntent, CmFeature, CmTfNamed, CmPrimariesNamed, CmDone,
};

void RegGlobal(void* d, wl_registry* reg, uint32_t name,
               const char* iface, uint32_t version) {
    if (std::strcmp(iface, wp_color_manager_v1_interface.name) == 0) {
        auto* cm = static_cast<ColorManager*>(d);
        const uint32_t bind_ver = version < 1u ? version : 1u;
        cm->manager = static_cast<wp_color_manager_v1*>(
            wl_registry_bind(reg, name, &wp_color_manager_v1_interface, bind_ver));
    }
}
void RegGlobalRemove(void*, wl_registry*, uint32_t) {}
const wl_registry_listener kRegListener = { RegGlobal, RegGlobalRemove };

// Bind the manager and enumerate its capabilities exactly once.
bool EnsureColorManager() {
    ColorManager& cm = Cm();
    if (cm.probed)
        return cm.manager != nullptr;
    cm.probed = true;

    GdkDisplay* gd = gdk_display_get_default();
    if (!gd || !GDK_IS_WAYLAND_DISPLAY(gd))
        return false;
    cm.display = gdk_wayland_display_get_wl_display(gd);
    if (!cm.display)
        return false;

    cm.queue = wl_display_create_queue(cm.display);
    wl_registry* reg = wl_display_get_registry(cm.display);
    wl_proxy_set_queue(reinterpret_cast<wl_proxy*>(reg), cm.queue);
    wl_registry_add_listener(reg, &kRegListener, &cm);
    wl_display_roundtrip_queue(cm.display, cm.queue);  // -> RegGlobal

    if (cm.manager) {
        wp_color_manager_v1_add_listener(cm.manager, &kCmListener, &cm);
        wl_display_roundtrip_queue(cm.display, cm.queue);  // -> supported_*/done
    }
    wl_registry_destroy(reg);
    return cm.manager != nullptr;
}

// Per-surface color-management object, keyed by the wl_surface it tags.
// get_surface raises a protocol error if called twice for one wl_surface, so
// this cache guarantees one per surface.
std::map<wl_surface*, wp_color_management_surface_v1*>& SurfaceMap() {
    static std::map<wl_surface*, wp_color_management_surface_v1*> m;
    return m;
}

#ifdef HAVE_WAYLAND_EGL
// Reach the GL canvas's private wl_surface using the same legal explicit
// template-instantiation trick the subsurface backport above relies on.
wl_surface* wxGLCanvasEGL::* g_wlSurfacePtr = nullptr;
template <auto Ptr> struct SurfaceAccessor { static int force_init; };
template <auto Ptr> int SurfaceAccessor<Ptr>::force_init = ((g_wlSurfacePtr = Ptr), 0);
template struct SurfaceAccessor<&wxGLCanvasEGL::m_wlSurface>;
#endif

// Wait for an image description to become ready (or fail).
struct DescState { bool done = false; bool ready = false; };
void DescFailed(void* d, wp_image_description_v1*, uint32_t, const char*) {
    static_cast<DescState*>(d)->done = true;
}
void DescReady(void* d, wp_image_description_v1*, uint32_t) {
    auto* s = static_cast<DescState*>(d); s->done = true; s->ready = true;
}
// ready2 (protocol v2) is intentionally left null: we bind wp_color_manager_v1
// at version 1, so only the v1 'ready' event is ever delivered. Zero-initialize
// the whole listener and set just the fields we use, which stays warning-free
// (no -Wmissing-field-initializers) and correct on older wayland-protocols
// without ready2, no matter how many events the listener grows.
const wp_image_description_v1_listener kDescListener = [] {
    wp_image_description_v1_listener l = {};
    l.failed = DescFailed;
    l.ready  = DescReady;
    return l;
}();

// Collect an image description's luminance info: the display peak, and the
// black floor the shadow end of the HDR transfer is anchored to.
//
// Max luminances come in whole cd/m² (nits). The minima do not -- they are
// fractional, and the protocol carries them multiplied by 10000, to four
// decimals, because a display's black is a hundredth of a nit on an LCD and a
// ten-thousandth on an OLED. Kept scaled here and divided out at the edge.
//
// target_luminance is the mastering/display target; luminances is the
// description's own range. The peak takes the target and falls back to the
// range, as it always has.
//
// The floor takes whichever of the two is higher. Reading the spec, the range
// looks like the one to trust -- it is defined as the real minimum display
// emission plus ambient flare, where the target is explicitly theoretical and
// "may not correspond to the luminance of light emitted on an actual display".
// In practice a compositor may leave the range's minimum at zero and put the
// panel's real black in the target (KWin on a 617-nit HDR monitor reports
// luminances.min_lum 0 and target_luminance.min_lum 50, i.e. 0.005 cd/m²), so
// trusting the range alone would read a floor of zero and anchor nothing.
// A zero carries no information -- no display emits nothing -- while the
// higher of the two is the floor that actually binds.
struct InfoState {
    uint32_t lum_max        = 0;  // luminances.max_lum
    uint32_t lum_min        = 0;  // luminances.min_lum, x10000
    uint32_t lum_ref        = 0;  // luminances.reference_lum: SDR white
    bool     has_lum        = false;
    uint32_t target_lum_max = 0;  // target_luminance.max_lum
    uint32_t target_lum_min = 0;  // target_luminance.min_lum, x10000
    bool     has_target_lum = false;
    uint32_t tf_named       = 0;      // tf_named, 0 when not sent
    bool     done           = false;
};
void InfoDone(void* d, wp_image_description_info_v1*) {
    static_cast<InfoState*>(d)->done = true;
}
void InfoLuminances(void* d, wp_image_description_info_v1*,
                    uint32_t min_lum, uint32_t max_lum, uint32_t ref_lum) {
    InfoState* is = static_cast<InfoState*>(d);
    is->lum_max = max_lum;
    is->lum_min = min_lum;
    is->lum_ref = ref_lum;
    is->has_lum = true;
}
void InfoTargetLuminance(void* d, wp_image_description_info_v1*,
                         uint32_t min_lum, uint32_t max_lum) {
    InfoState* is = static_cast<InfoState*>(d);
    is->target_lum_max = max_lum;
    is->target_lum_min = min_lum;
    is->has_target_lum = true;
}

// The compositor emits one event per property it knows about, so describing an
// HDR output delivers primaries/transfer/target events too, not just the
// luminances we read. libwayland dispatches every event the compositor sends
// and calls wl_abort (or, on older versions, jumps through a null pointer) if
// the listener slot for a delivered event is NULL -- so every slot must point
// at a real function even when we ignore the payload. These are the no-op stubs
// for the events we don't consume.
void InfoIccFile(void*, wp_image_description_info_v1*, int32_t fd, uint32_t) {
    // The fd is handed to us and we own it; close it so each probe doesn't leak.
    if (fd >= 0)
        close(fd);
}
void InfoPrimaries(void*, wp_image_description_info_v1*,
                   int32_t, int32_t, int32_t, int32_t,
                   int32_t, int32_t, int32_t, int32_t) {}
void InfoPrimariesNamed(void*, wp_image_description_info_v1*, uint32_t) {}
void InfoTfPower(void*, wp_image_description_info_v1*, uint32_t) {}
void InfoTfNamed(void* d, wp_image_description_info_v1*, uint32_t tf) {
    static_cast<InfoState*>(d)->tf_named = tf;
}
void InfoTargetPrimaries(void*, wp_image_description_info_v1*,
                         int32_t, int32_t, int32_t, int32_t,
                         int32_t, int32_t, int32_t, int32_t) {}
void InfoTargetMaxCll(void*, wp_image_description_info_v1*, uint32_t) {}
void InfoTargetMaxFall(void*, wp_image_description_info_v1*, uint32_t) {}

// Every event slot is populated (real handler or no-op stub); see above.
const wp_image_description_info_v1_listener kInfoListener = [] {
    wp_image_description_info_v1_listener l = {};
    l.done             = InfoDone;
    l.icc_file         = InfoIccFile;
    l.primaries        = InfoPrimaries;
    l.primaries_named  = InfoPrimariesNamed;
    l.tf_power         = InfoTfPower;
    l.tf_named         = InfoTfNamed;
    l.luminances       = InfoLuminances;
    l.target_primaries = InfoTargetPrimaries;
    l.target_luminance = InfoTargetLuminance;
    l.target_max_cll   = InfoTargetMaxCll;
    l.target_max_fall  = InfoTargetMaxFall;
    return l;
}();

}  // namespace

bool WaylandHdrPqSupported() {
    if (!IsWayland() || !EnsureColorManager())
        return false;
    const ColorManager& cm = Cm();
    return cm.feat_parametric && cm.tf_pq && cm.prim_bt2020;
}

bool WaylandSetWlSurfaceHdrPq(wl_surface* wls,
                              float ref_white_nits, float peak_nits) {
    if (!wls || !WaylandHdrPqSupported())
        return false;
    ColorManager& cm = Cm();

    // Build a parametric BT.2020 + ST2084 PQ image description. tf + primaries
    // is a complete parameter set, but a PQ description with no luminance
    // metadata leaves the compositor assuming the PQ default content range (up
    // to 10000 nits). KWin then tone-maps that phantom 0..10000 range down to
    // the display, squashing our real highlights -- which only reach peak_nits
    // -- back down near the reference white, so the highlight-knee boost is
    // invisible and white reads no brighter than SDR. Declare the actual
    // content luminance envelope so the compositor maps our peak to the display
    // peak instead. The named-PQ default reference white (203 nits, the SDR
    // anchor) is intentionally left untouched: our encoder bakes the chosen
    // reference white into the signal as absolute nits, and re-anchoring it
    // here would cancel that out.
    wp_image_description_creator_params_v1* params =
        wp_color_manager_v1_create_parametric_creator(cm.manager);
    wp_image_description_creator_params_v1_set_tf_named(
        params, WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_ST2084_PQ);
    wp_image_description_creator_params_v1_set_primaries_named(
        params, WP_COLOR_MANAGER_V1_PRIMARIES_BT2020);

    // Round to whole nits; the protocol carries these as integer cd/m².
    const uint32_t peak_cd  = static_cast<uint32_t>(
        std::max(1.0f, peak_nits) + 0.5f);
    const uint32_t ref_cd   = static_cast<uint32_t>(
        std::max(1.0f, ref_white_nits) + 0.5f);
    // max_fall (frame-average) must not exceed max_cll (peak).
    const uint32_t fall_cd  = std::min(peak_cd, ref_cd);

    // Mastering luminance defines the target color volume the compositor tone-
    // maps toward. min_lum is cd/m² * 10000 (here 0); max_lum is unscaled. This
    // is the request that tells KWin "content tops out at peak_nits, not
    // 10000". Gated on the set_mastering_display_primaries feature.
    if (cm.feat_mastering) {
        wp_image_description_creator_params_v1_set_mastering_luminance(
            params, 0u, peak_cd);
    }
    // Static HDR (CTA-861) content light levels; ungated, undefined by default.
    // These also feed the compositor's tone-mapping ceiling.
    wp_image_description_creator_params_v1_set_max_cll(params, peak_cd);
    wp_image_description_creator_params_v1_set_max_fall(params, fall_cd);

    // create() consumes (destroys) the params object.
    wp_image_description_v1* desc =
        wp_image_description_creator_params_v1_create(params);

    DescState st;
    wp_image_description_v1_add_listener(desc, &kDescListener, &st);
    while (!st.done) {
        if (wl_display_roundtrip_queue(cm.display, cm.queue) < 0)
            break;
    }
    if (!st.ready) {
        wp_image_description_v1_destroy(desc);
        return false;
    }

    wp_color_management_surface_v1*& surf = SurfaceMap()[wls];
    if (!surf) {
        surf = wp_color_manager_v1_get_surface(cm.manager, wls);
        wl_proxy_set_queue(reinterpret_cast<wl_proxy*>(surf), cm.queue);
    }
    // Pending surface state; applied on the next wl_surface commit (the
    // renderer's eglSwapBuffers / shm attach+commit). The compositor keeps its
    // own reference to the description, so we can drop ours immediately.
    wp_color_management_surface_v1_set_image_description(
        surf, desc, WP_COLOR_MANAGER_V1_RENDER_INTENT_PERCEPTUAL);
    wp_image_description_v1_destroy(desc);
    wl_display_flush(cm.display);
    return true;
}

void WaylandClearWlSurfaceColor(wl_surface* wls) {
    auto& m = SurfaceMap();
    auto it = m.find(wls);
    if (it == m.end())
        return;
    if (it->second)
        wp_color_management_surface_v1_destroy(it->second);
    m.erase(it);
    if (Cm().display)
        wl_display_flush(Cm().display);
}

namespace {

// One trip to the compositor for the image description of `wlout`, filling in
// whatever events it sends. False when there is no description to read.
bool QueryOutputInfo(wl_output* wlout, InfoState* out) {
    if (!wlout || !IsWayland() || !EnsureColorManager())
        return false;
    ColorManager& cm = Cm();

    // Ask the compositor for the output's image description, then its info.
    // All proxies run on our private queue so roundtrips don't reenter GTK's
    // default-queue dispatch. The wl_output is GDK's; we only pass it as an
    // argument, so its event queue is irrelevant.
    wp_color_management_output_v1* cmout =
        wp_color_manager_v1_get_output(cm.manager, wlout);
    wl_proxy_set_queue(reinterpret_cast<wl_proxy*>(cmout), cm.queue);
    wp_image_description_v1* desc =
        wp_color_management_output_v1_get_image_description(cmout);
    wl_proxy_set_queue(reinterpret_cast<wl_proxy*>(desc), cm.queue);

    bool got = false;
    DescState ds;
    wp_image_description_v1_add_listener(desc, &kDescListener, &ds);
    while (!ds.done) {
        if (wl_display_roundtrip_queue(cm.display, cm.queue) < 0)
            break;
    }
    if (ds.ready) {
        wp_image_description_info_v1* info =
            wp_image_description_v1_get_information(desc);
        wl_proxy_set_queue(reinterpret_cast<wl_proxy*>(info), cm.queue);
        wp_image_description_info_v1_add_listener(info, &kInfoListener, out);
        while (!out->done) {
            if (wl_display_roundtrip_queue(cm.display, cm.queue) < 0)
                break;
        }
        got = out->done;
        wp_image_description_info_v1_destroy(info);
    }

    wp_image_description_v1_destroy(desc);
    wp_color_management_output_v1_destroy(cmout);
    return got;
}

uint32_t OutputPeakNits(const InfoState& is) {
    return is.target_lum_max ? is.target_lum_max : is.lum_max;
}

// In HDR mode where the output can go brighter than its SDR white. Not the
// transfer function: KWin describes an output in its blending space, gamma 2.2
// with the luminance range extended (a laptop panel in HDR mode: 617 nits over
// an SDR white of 281), never as PQ; a compositor that does say PQ is in HDR
// mode by that alone.
bool OutputInHdrMode(const InfoState& is) {
    return is.tf_named == WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_ST2084_PQ ||
           (is.has_lum && is.lum_ref > 0 && OutputPeakNits(is) > is.lum_ref);
}

// The wl_output of the monitor GDK puts `gdk_window` on, else the primary
// monitor's, else the first one's.
wl_output* FallbackOutput(void* gdk_window) {
    GdkDisplay* gd = gdk_display_get_default();
    if (!gd)
        return nullptr;
    GdkMonitor* mon = gdk_window
        ? gdk_display_get_monitor_at_window(gd, static_cast<GdkWindow*>(gdk_window))
        : nullptr;
    if (!mon)
        mon = gdk_display_get_primary_monitor(gd);
    if (!mon)
        mon = gdk_display_get_monitor(gd, 0);
    if (!mon || !GDK_IS_WAYLAND_MONITOR(mon))
        return nullptr;
    // gdk_wayland_monitor_get_wl_output() takes a GdkMonitor* (the
    // GDK_IS_WAYLAND_MONITOR() check above already confirms the backend);
    // wrapping it in GDK_WAYLAND_MONITOR() yields an incomplete type that
    // does not convert back to GdkMonitor* under C++.
    return gdk_wayland_monitor_get_wl_output(mon);
}

}  // namespace

bool WaylandWindowOutputs(void* gdk_window, std::vector<WaylandOutputColor>* out) {
    out->clear();
    if (!IsWayland() || !EnsureColorManager())
        return false;
    // The tracked surfaces give every output the window is on; without one (the
    // OpenGL renderer draws to wx's surface, and nothing is up before the first
    // panel) only the monitor GDK places the window on is known.
    std::vector<wl_output*> outputs = TrackedOutputs();
    if (outputs.empty()) {
        if (wl_output* output = FallbackOutput(gdk_window))
            outputs.push_back(output);
    }
    for (wl_output* output : outputs) {
        InfoState is;
        if (!QueryOutputInfo(output, &is))
            continue;
        WaylandOutputColor color;
        color.peak_nits = OutputPeakNits(is);
        color.hdr = OutputInHdrMode(is);
        // Scaled by 10000 on the wire; see InfoState.
        const uint32_t scaled = std::max(is.has_lum ? is.lum_min : 0u,
                                         is.has_target_lum ? is.target_lum_min : 0u);
        color.min_nits = static_cast<float>(scaled) / 10000.0f;
        out->push_back(color);
    }
    return !out->empty();
}

bool WaylandAnyOutputHdr() {
    if (!IsWayland() || !EnsureColorManager())
        return false;
    GdkDisplay* gd = gdk_display_get_default();
    const int n = gd ? gdk_display_get_n_monitors(gd) : 0;
    for (int i = 0; i < n; i++) {
        GdkMonitor* mon = gdk_display_get_monitor(gd, i);
        if (!mon || !GDK_IS_WAYLAND_MONITOR(mon))
            continue;
        InfoState is;
        if (QueryOutputInfo(gdk_wayland_monitor_get_wl_output(mon), &is) &&
            OutputInHdrMode(is))
            return true;
    }
    return false;
}

uint32_t WaylandDisplayPeakNits(void* gdk_window) {
    std::vector<WaylandOutputColor> outputs;
    if (!WaylandWindowOutputs(gdk_window, &outputs))
        return 0;
    uint32_t peak = 0;
    for (const WaylandOutputColor& o : outputs) {
        if (o.peak_nits && (!peak || o.peak_nits < peak))
            peak = o.peak_nits;
    }
    return peak;
}

float WaylandDisplayMinNits(void* gdk_window) {
    std::vector<WaylandOutputColor> outputs;
    if (!WaylandWindowOutputs(gdk_window, &outputs))
        return 0.0f;
    float floor_nits = 0.0f;
    for (const WaylandOutputColor& o : outputs)
        floor_nits = std::max(floor_nits, o.min_nits);
    return floor_nits;
}

#ifdef HAVE_WAYLAND_EGL
// Thin shims tagging the GL canvas's own EGL wl_surface.
bool WaylandSetSurfaceHdrPq(wxGLCanvasEGL* canvas,
                            float ref_white_nits, float peak_nits) {
    if (!canvas)
        return false;
    return WaylandSetWlSurfaceHdrPq(canvas->*g_wlSurfacePtr, ref_white_nits, peak_nits);
}

void WaylandClearSurfaceColor(wxGLCanvasEGL* canvas) {
    if (canvas)
        WaylandClearWlSurfaceColor(canvas->*g_wlSurfacePtr);
}
#endif  // HAVE_WAYLAND_EGL
#endif // HAVE_WAYLAND_CM
