/*
 * See LICENSE file for copyright and license details.
 */
#include <fcntl.h>
#include <getopt.h>
#include <libinput.h>
#include <limits.h>
#include <linux/input-event-codes.h>
#include <math.h>
#include <libdrm/drm_fourcc.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <wayland-server-core.h>
#include <wlr/backend.h>
#include <wlr/backend/libinput.h>
#include <wlr/render/allocator.h>
#include <wlr/render/swapchain.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/types/wlr_alpha_modifier_v1.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_cursor.h>
#include <wlr/types/wlr_cursor_shape_v1.h>
#include <wlr/types/wlr_data_control_v1.h>
#include <wlr/types/wlr_data_device.h>
#include <wlr/types/wlr_drm.h>
#include <wlr/types/wlr_export_dmabuf_v1.h>
#include <wlr/types/wlr_ext_data_control_v1.h>
#include <wlr/types/wlr_ext_foreign_toplevel_list_v1.h>
#include <wlr/types/wlr_ext_image_capture_source_v1.h>
#include <wlr/types/wlr_ext_image_copy_capture_v1.h>
#include <wlr/types/wlr_ext_workspace_v1.h>
#include <wlr/types/wlr_fractional_scale_v1.h>
#include <wlr/types/wlr_gamma_control_v1.h>
#include <wlr/types/wlr_idle_inhibit_v1.h>
#include <wlr/types/wlr_idle_notify_v1.h>
#include <wlr/types/wlr_input_device.h>
#include <wlr/types/wlr_keyboard.h>
#include <wlr/types/wlr_keyboard_group.h>
#include <wlr/types/wlr_layer_shell_v1.h>
#include <wlr/types/wlr_linux_dmabuf_v1.h>
#include <wlr/types/wlr_linux_drm_syncobj_v1.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_output_management_v1.h>
#include <wlr/types/wlr_output_power_management_v1.h>
#include <wlr/types/wlr_output_swapchain_manager.h>
#include <wlr/types/wlr_pointer.h>
#include <wlr/types/wlr_pointer_constraints_v1.h>
#include <wlr/types/wlr_presentation_time.h>
#include <wlr/types/wlr_primary_selection.h>
#include <wlr/types/wlr_primary_selection_v1.h>
#include <wlr/types/wlr_relative_pointer_v1.h>
/* wasp: SceneFX -- drop-in replacement for wlroots' own wlr_scene.h
 * (same struct/function names, confirmed source-compatible -- every
 * existing wlr_scene_*() call site in this file needs zero changes),
 * adds rounded corners + blur (wasp.border.radius/wasp.blur, see
 * NOTES.md item 7). clipped_region.h/fx_renderer.h are scenefx-only
 * additions, no wlroots equivalent.
 * clipped_region.h (pulled in transitively by wlr_scene.h too) trips
 * -Wpedantic on its own macro-generated corner_radii_*() definitions
 * (a stray trailing ';' after each) -- their bug, not wasp's; scoped
 * push/pop so it doesn't mask a real -Wpedantic hit anywhere else. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
#include <scenefx/types/wlr_scene.h>
#include <scenefx/types/fx/clipped_region.h>
#include <scenefx/render/fx_renderer/fx_renderer.h>
#pragma GCC diagnostic pop
#include <wlr/types/wlr_screencopy_v1.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_server_decoration.h>
#include <wlr/types/wlr_session_lock_v1.h>
#include <wlr/types/wlr_single_pixel_buffer_v1.h>
#include <wlr/types/wlr_subcompositor.h>
#include <wlr/types/wlr_viewporter.h>
#include <wlr/types/wlr_virtual_keyboard_v1.h>
#include <wlr/types/wlr_virtual_pointer_v1.h>
#include <wlr/types/wlr_xcursor_manager.h>
#include <wlr/types/wlr_xdg_activation_v1.h>
#include <wlr/types/wlr_xdg_decoration_v1.h>
#include <wlr/types/wlr_xdg_output_v1.h>
#include <wlr/types/wlr_xdg_shell.h>
#include <wlr/interfaces/wlr_buffer.h>
#include <wlr/util/log.h>
#include <wlr/util/region.h>
#include <wlr/util/transform.h>
#include <xkbcommon/xkbcommon.h>
#ifdef XWAYLAND
#include <wlr/xwayland.h>
#include <xcb/xcb.h>
#include <xcb/xcb_icccm.h>
#endif

#include "xdg-shell-protocol.h"
#include "util.h"
#include "drwl.h"
#include "luaconfig.h"

/* macros */
#define MAX(A, B)               ((A) > (B) ? (A) : (B))
#define MIN(A, B)               ((A) < (B) ? (A) : (B))
#define CLEANMASK(mask)         (mask & ~WLR_MODIFIER_CAPS)
#define VISIBLEON(C, M)         ((M) && (C)->mon == (M) && ((C)->tags & (M)->tagset[(M)->seltags]))
#define LENGTH(X)               (sizeof X / sizeof X[0])
#define END(A)                  ((A) + LENGTH(A))
#define TAGMASK                 ((1u << LENGTH(tags)) - 1)
/* wasp: one tag bit reserved above TAGMASK for hidden named scratchpads
 * (wasp.scratchpad in config.lua) -- never part of any monitor's normal
 * tagset (view()/tag()/toggletag() etc. only ever touch TAGMASK bits), so
 * a scratchpad client with tags == SPTAG is invisible everywhere until
 * togglescratchpad() puts it back on a real tag. Shared by every named
 * scratchpad slot -- which slot a given client belongs to is tracked
 * separately via its own `scratchpad` field, not via distinct tag bits
 * per slot. See wasp.c's togglescratchpad(). */
#define SPTAG                   (1u << LENGTH(tags))
#define LISTEN(E, L, H)         wl_signal_add((E), ((L)->notify = (H), (L)))
#define LISTEN_STATIC(E, H)     do { struct wl_listener *_l = ecalloc(1, sizeof(*_l)); _l->notify = (H); wl_signal_add((E), _l); } while (0)
#define TEXTW(mon, text)        (drwl_font_getwidth(mon->drw, text) + mon->lrpad)

/* enums */
enum { SchemeNorm, SchemeSel, SchemeUrg }; /* color schemes */
enum { CurNormal, CurPressed, CurMove, CurResize }; /* cursor */
/* wasp: animations (wasp.animations, see NOTES.md item 3, luaconfig.h) --
 * which kind of tween a Client.anim (or a ClosingClient) is currently
 * running. AnimNone means "not animating, geometry applied instantly" --
 * the default whenever wasp.animations.enable is false. */
enum { AnimNone, AnimOpen, AnimClose, AnimMove, AnimTag };
enum { XDGShell, LayerShell, X11 }; /* client types */
enum { LyrBg, LyrBottom, LyrTile, LyrFloat, LyrTop, LyrFS, LyrUnmanaged, LyrOverview, LyrOverlay,
	LyrBlock, NUM_LAYERS }; /* scene layers */
enum { ClkTagBar, ClkLtSymbol, ClkStatus, ClkTitle, ClkClient, ClkRoot }; /* clicks */

/* Arg is defined in luaconfig.h now (both wasp.c and luaconfig.c need the
 * exact same layout -- see that header). */

typedef struct {
	unsigned int click;
	unsigned int mod;
	unsigned int button;
	void (*func)(const Arg *);
	const Arg arg;
} Button;

/* wasp: per-client animation state, embedded by value in Client below.
 * pending_action is a one-shot flag set before the *next* resize() call so
 * that call knows to treat it as an OPEN or TAG tween rather than a plain
 * MOVE -- self-clearing, consumed by start_animation() (see mapnotify()/
 * tagin() for where it's set). tag_hide_after marks a TAG-out tween: the
 * scene node stays enabled (still visibly sliding away) for the whole
 * tween and is only disabled once it completes -- see animate_client(). */
struct wasp_animation {
	int action, pending_action, running, tag_hide_after;
	uint32_t time_started, duration; /* ms, CLOCK_MONOTONIC */
	struct wlr_box initial, target, current;
	float opacity_from, opacity_to; /* AnimOpen fade only */
	float opacity_now; /* last opacity actually applied -- the resume point
	                     * if a still-running OPEN gets retargeted, same
	                     * role `current` plays for position; without this,
	                     * retargeting (e.g. tile() correcting another
	                     * client's slot right after this one mapped, which
	                     * resets time_started) would restart the fade from
	                     * opacity_from instead of resuming, visibly
	                     * flashing back down first. */
	int open_pending; /* set once in mapnotify(), cleared on this tween's
	                    * first real animate_client() tick (matching
	                    * MangoWC's own is_pending_open_animation) -- while
	                    * true, every start_animation() OPEN arm
	                    * *recomputes* open_animation_from() fresh against
	                    * whatever c->geom currently is, rather than
	                    * reusing a stale interpolated box from an earlier,
	                    * possibly wrongly-scaled arm. Needed because a
	                    * freshly mapped client can commit its first real,
	                    * correctly fractional-scale-negotiated frame
	                    * *after* wasp has already armed (and briefly
	                    * ticked) the open tween against an earlier,
	                    * not-yet-negotiated one -- confirmed live
	                    * (2026-08-14): the zoomed-in content overflowed
	                    * the border by ~25%, exactly the configured output
	                    * scale, only on a client's very first ever open,
	                    * self-correcting afterwards. */
};

typedef struct Monitor Monitor;
typedef struct {
	/* Must keep this field first */
	unsigned int type; /* XDGShell or X11* */

	Monitor *mon;
	struct wlr_scene_tree *scene;
	/* wasp: a single full-size rect (content + 2*bw) sitting *behind*
	 * the content, corners rounded (wasp.border.radius) and a rounded
	 * hole punched over the content area via
	 * wlr_scene_rect_set_clipped_region() -- replaces dwm's original 4
	 * separate strip rects (plain rects can't be rounded/blurred, and
	 * scenefx's own tinywl.c reference confirms this exact single-rect
	 * shape, see NOTES.md item 7). Positioned at local (0, 0) within
	 * c->scene, same convention already used for everything else here
	 * (c->scene's own node position is the outer, border-inclusive
	 * box's top-left -- confirmed against MangoWC's own identical
	 * positioning, not tinywl's negative-offset one, so nothing that
	 * already assumes this (animations, item 9's sync_shield()) needs
	 * to change). */
	struct wlr_scene_rect *border;
	/* wasp: per-window blur-behind (wasp.blur.enable, NOTES.md item 7) --
	 * NULL unless blur_enable, lowered below both border and content so
	 * they render on top of the blurred backdrop it shows through any
	 * transparency in either. Sized/positioned/rounded in lockstep with
	 * the border/content in apply_client_geom(). */
	struct wlr_scene_blur *blur;
	struct wlr_scene_tree *scene_surface;
	struct wl_list link;
	struct wl_list flink;
	struct wlr_box geom; /* layout-relative, includes border */
	struct wlr_box prev; /* layout-relative, includes border */
	struct wlr_box overview_box; /* temporary placement for the card being built */
	struct wlr_box bounds; /* only width and height are used */
	/* wasp: animation state (wasp.animations) -- see start_animation()/
	 * animate_client() in wasp.c. action/running/AnimNone when nothing is
	 * animating (the default with wasp.animations.enable = false); target
	 * is normally == geom, except during a TAG-out tween, where geom is
	 * deliberately left as the real, restorable position and target holds
	 * the off-screen box instead (see tagout()). current is both "where
	 * this client visually is right now" and the resume point if a new
	 * tween interrupts a running one (see start_animation()). */
	struct wasp_animation anim;
	union {
		struct wlr_xdg_surface *xdg;
		struct wlr_xwayland_surface *xwayland;
	} surface;
	struct wlr_xdg_toplevel_decoration_v1 *decoration;
	struct wl_listener commit;
	struct wl_listener map;
	struct wl_listener maximize;
	struct wl_listener unmap;
	struct wl_listener destroy;
	struct wl_listener set_title;
	struct wl_listener fullscreen;
	struct wl_listener set_decoration_mode;
	struct wl_listener destroy_decoration;
#ifdef XWAYLAND
	struct wl_listener activate;
	struct wl_listener associate;
	struct wl_listener dissociate;
	struct wl_listener configure;
	struct wl_listener set_geometry;
	struct wl_listener set_hints;
#endif
	unsigned int bw;
	uint32_t tags;
	int isfloating, isurgent, isfullscreen;
	uint32_t resize; /* configure serial of a pending resize */
	/* wasp: name of the wasp.scratchpad slot this client belongs to, or
	 * NULL for an ordinary client -- set once in mapnotify() when a
	 * pending spawn's app_id matches (see togglescratchpad()). Kept on
	 * the Client itself, not looked up in the `scratchpads` array, so it
	 * survives a config reload even though that array gets rebuilt from
	 * scratch each time. */
	const char *scratchpad;
	/* wasp: modern screen-capture protocol + per-window capture privacy
	 * (NOTES.md item 9) -- ext_toplevel/capture_scene/capture_source let
	 * a client request to capture just this one window instead of a
	 * whole output (see mapnotify()/unmapnotify() and
	 * handle_new_toplevel_capture_request()); shield_when_capture (set
	 * from wasp.rules, see applyrules()) refuses that per-window request
	 * outright, and shield is a solid rect swapped in for the duration
	 * of any real whole-output capture session regardless of which
	 * client is being captured (see sync_shield()). */
	struct wlr_ext_foreign_toplevel_handle_v1 *ext_toplevel;
	struct wlr_scene *capture_scene;
	struct wlr_ext_image_capture_source_v1 *capture_source;
	struct wlr_scene_rect *shield;
	int shield_when_capture;
} Client;

/* Key is defined in luaconfig.h now too -- luaconfig.c builds keys[]
 * entries out of it at runtime, so it can't live only in wasp.c anymore. */

typedef struct {
	struct wlr_keyboard_group *wlr_group;

	/* wasp: level 0/1 keysyms first (layout-independent: Mod+Shift+2
	 * matches a "2" binding on any layout), then the effective keysym,
	 * so bindings only reachable through it (XF86Switch_VT_n,
	 * Terminate_Server) and existing configs keep working. */
	xkb_keysym_t keysyms[3];
	uint32_t mods;
	struct wl_event_source *key_repeat_source;

	struct wl_listener modifiers;
	struct wl_listener key;
	struct wl_listener destroy;
} KeyboardGroup;

typedef struct {
	/* Must keep this field first */
	unsigned int type; /* LayerShell */

	Monitor *mon;
	struct wlr_scene_tree *scene;
	struct wlr_scene_tree *popups;
	struct wlr_scene_layer_surface_v1 *scene_layer;
	struct wl_list link;
	int mapped;
	struct wlr_layer_surface_v1 *layer_surface;

	struct wl_listener destroy;
	struct wl_listener unmap;
	struct wl_listener surface_commit;
} LayerSurface;

typedef void (*PlaceClient)(Client *, struct wlr_box, void *);

typedef struct {
	const char *symbol;
	int (*arrange)(Monitor *, uint32_t, PlaceClient, void *);
} Layout;

typedef struct {
	struct wlr_buffer base;
	struct wl_listener release;
	bool busy;
	Img *image;
	uint32_t data[];
} Buffer;

struct Monitor {
	struct wl_list link;
	struct wlr_output *wlr_output;
	struct wlr_scene_output *scene_output;
	struct wlr_scene_buffer *scene_buffer; /* bar buffer */
	struct wlr_scene_rect *fullscreen_bg; /* See createmon() for info */
	/* wasp: background/wallpaper blur (wasp.blur.enable, NOTES.md item
	 * 7) -- one wlr_scene_optimized_blur per output, NULL unless
	 * blur_enable. Blurs everything below it in the scene (the
	 * wallpaper/root background, same "optimized" pre-blurred-backdrop
	 * idea ashwc/MangoWC both use), sized to the output in
	 * createmon()/updatemons(). Separate mechanism from a per-window
	 * Client.blur -- that one blurs what's *behind a specific client*;
	 * this blurs the desktop itself. */
	struct wlr_scene_optimized_blur *blur;
	struct wl_listener frame;
	struct wl_listener destroy;
	struct wl_listener request_state;
	struct wl_listener commit_lock_surface;
	struct wl_listener destroy_lock_surface;
	struct wlr_session_lock_surface_v1 *lock_surface;
	struct wlr_box m; /* monitor area, layout-relative */
	struct {
		int width, height;
		int real_width, real_height; /* non-scaled */
		float scale;
	} b; /* bar area */
	struct wlr_box w; /* window area, layout-relative */
	struct wl_list layers[4]; /* LayerSurface.link */
	const Layout *lt[2];
	unsigned int seltags;
	unsigned int sellt;
	uint32_t tagset[2];
	float mfact;
	int gamma_lut_changed;
	int nmaster;
	char ltsymbol[16];
	int asleep;
	Drwl *drw;
	Buffer *pool[2];
	int lrpad;
	/* wasp: ext-workspace-v1 -- exposes this monitor's tags as Wayland
	 * workspaces for external shells that know the protocol (Utumno,
	 * quickshell-d77, helium-d77, fabric-d77 -- none of them show any
	 * workspace list at all against dwl/wasp without this). One group
	 * per monitor (tags are genuinely per-monitor in dwl, not global --
	 * see VISIBLEON()), LENGTH(tags) workspace handles inside it,
	 * ecalloc'd in createmon(), freed in cleanupmon(). NULL if
	 * ext_workspace_mgr itself failed to create (see setup()). */
	struct wlr_ext_workspace_group_handle_v1 *ext_group;
	struct wlr_ext_workspace_handle_v1 **ext_workspaces;
};

/* MonitorRule is defined in luaconfig.h now (both wasp.c and luaconfig.c
 * need the exact same layout -- see Rule's own comment above for why
 * this pattern keeps recurring in this file). */

typedef struct {
	struct wlr_pointer_constraint_v1 *constraint;
	struct wl_listener destroy;
} PointerConstraint;

/* wasp: stashed in a struct wlr_ext_workspace_handle_v1's own `data` field
 * (see createmon()) so extworkspacecommit() can recover which Monitor and
 * which 0-based tag index an ACTIVATE/DEACTIVATE request's handle means --
 * the reverse direction of m->ext_workspaces[tag]. */
typedef struct {
	Monitor *mon;
	unsigned int tag;
} ExtWorkspaceTag;

/* Rule is defined in luaconfig.h now (both wasp.c and luaconfig.c need the
 * exact same layout -- see that header, and Arg/Key's own comment above
 * for why this pattern is used repeatedly in this file). */

typedef struct {
	struct wlr_scene_tree *scene;

	struct wlr_session_lock_v1 *lock;
	struct wl_listener new_surface;
	struct wl_listener unlock;
	struct wl_listener destroy;
} SessionLock;

/* wasp: a closing window's scene-graph snapshot (wasp.animations, CLOSE).
 * The real Client is freed by unmapnotify()'s normal path immediately --
 * there's nothing left on it to animate -- so a closing tween needs its
 * own lightweight, self-contained copy of what was on screen. init_closing_client()
 * builds one (snapshot_buffer_iter() clones each live wlr_scene_buffer),
 * tick_closing_clients() ticks and self-destructs it. See NOTES.md item 3. */
typedef struct {
	struct wl_list link; /* closing_clients */
	struct wlr_scene_tree *tree; /* detached clone, reparented into the live client's old layer */
	struct wlr_box from, to;
	uint32_t time_started, duration;
} ClosingClient;

/* wasp: cubic-bezier easing curve baked to a lookup table -- see ease() for
 * why (the Bezier's x(t) isn't closed-form invertible). One table per
 * AnimOpen/AnimClose/AnimMove/AnimTag action, indexed directly by that
 * enum (index 0, AnimNone, is never used/baked). */
#define ANIM_LUT_N 256
struct wasp_curve {
	float x[ANIM_LUT_N], y[ANIM_LUT_N];
};

/* function declarations */
static void applybounds(Client *c, struct wlr_box *box, const struct wlr_box *bbox);
static void applyrules(Client *c);
/* wasp: animations (wasp.animations, see NOTES.md item 3, luaconfig.h) */
static uint32_t now_ms(void);
static uint32_t anim_duration(int action);
static void bake_curve(struct wasp_bezier bz, struct wasp_curve *out);
static float ease(float p, int action);
static struct wlr_box zoom_box(struct wlr_box b, float ratio);
static struct wlr_box open_animation_from(Client *c);
static struct wlr_box tag_edge_box(Monitor *m, struct wlr_box real);
static void scale_buffer_iter(struct wlr_scene_buffer *buffer, int sx, int sy, void *data);
static void radius_buffer_iter(struct wlr_scene_buffer *buffer, int sx, int sy, void *data);
static void apply_client_geom(Client *c, struct wlr_box vis);
static void start_animation(Client *c);
static void reschedule_all_outputs(void);
static int animate_client(Client *c);
static void tagin(Client *c, Monitor *m);
static void tagout(Client *c, Monitor *m);
static void snapshot_buffer_iter(struct wlr_scene_buffer *buffer, int sx, int sy, void *data);
static void init_closing_client(Client *c);
static int tick_closing_clients(void);
/* wasp: modern screen-capture protocol + per-window capture privacy
 * (wasp.rules' shield_when_capture, see NOTES.md item 9) */
static void sync_shield(Client *c, struct wlr_box vis);
static void handle_new_toplevel_capture_request(struct wl_listener *listener, void *data);
static void handle_image_copy_capture_new_session(struct wl_listener *listener, void *data);
static void overview_damage(Monitor *m);
static void overview_dismiss(void);
static void overview_motion(void);
static void overview_select(int index);
static bool overview_key(xkb_keysym_t sym);
static bool overview_button(uint32_t button, bool pressed);
static void toggleoverview(const Arg *arg);
static void setclienttags(Client *c, uint32_t newtags);
static void overview_new_surface(struct wl_listener *listener, void *data);
static void arrange(Monitor *m);
static void arrangelayer(Monitor *m, struct wl_list *list,
		struct wlr_box *usable_area, int exclusive);
static void arrangelayers(Monitor *m);
static void autostartexec(void);
static void axisnotify(struct wl_listener *listener, void *data);
static void backenddestroy(struct wl_listener *listener, void *data);
static bool baracceptsinput(struct wlr_scene_buffer *buffer, double *sx, double *sy);
static void bufdestroy(struct wlr_buffer *buffer);
static bool bufdatabegin(struct wlr_buffer *buffer, uint32_t flags,
		void **data, uint32_t *format, size_t *stride);
static void bufdataend(struct wlr_buffer *buffer);
static Buffer *bufmon(Monitor *m);
static void bufrelease(struct wl_listener *listener, void *data);
static void buttonpress(struct wl_listener *listener, void *data);
static void chvt(const Arg *arg);
static void checkidleinhibitor(struct wlr_surface *exclude);
static void cleanup(void);
static void cleanupmon(struct wl_listener *listener, void *data);
static void cleanuplisteners(void);
static void closemon(Monitor *m);
static void commitlayersurfacenotify(struct wl_listener *listener, void *data);
static void commitlocksurface(struct wl_listener *listener, void *data);
static void commitnotify(struct wl_listener *listener, void *data);
static void commitpopup(struct wl_listener *listener, void *data);
static void createdecoration(struct wl_listener *listener, void *data);
static void createidleinhibitor(struct wl_listener *listener, void *data);
static void createkeyboard(struct wlr_keyboard *keyboard);
static KeyboardGroup *createkeyboardgroup(void);
static void createlayersurface(struct wl_listener *listener, void *data);
static void createlocksurface(struct wl_listener *listener, void *data);
static void createmon(struct wl_listener *listener, void *data);
static void createnotify(struct wl_listener *listener, void *data);
static void createpointer(struct wlr_pointer *pointer);
static void createpointerconstraint(struct wl_listener *listener, void *data);
static void createpopup(struct wl_listener *listener, void *data);
static void cursorconstrain(struct wlr_pointer_constraint_v1 *constraint);
static void cursorframe(struct wl_listener *listener, void *data);
static void cursorwarptohint(void);
static void destroydecoration(struct wl_listener *listener, void *data);
static void destroydragicon(struct wl_listener *listener, void *data);
static void destroyidleinhibitor(struct wl_listener *listener, void *data);
static void destroylayersurfacenotify(struct wl_listener *listener, void *data);
static void destroylock(SessionLock *lock, int unlocked);
static void destroylocksurface(struct wl_listener *listener, void *data);
static void destroynotify(struct wl_listener *listener, void *data);
static void destroypointerconstraint(struct wl_listener *listener, void *data);
static void destroysessionlock(struct wl_listener *listener, void *data);
static void destroykeyboardgroup(struct wl_listener *listener, void *data);
static Monitor *dirtomon(enum wlr_direction dir);
static int dwindle(Monitor *m, uint32_t mask, PlaceClient place, void *data);
static void drawbar(Monitor *m);
static void drawbars(void);
static void extworkspacecommit(struct wl_listener *listener, void *data);
static void focusclient(Client *c, int lift);
static void focusmon(const Arg *arg);
static void focusstack(const Arg *arg);
static void focusdir(const Arg *arg);
static void swapdir(const Arg *arg);
static Client *focustop(Monitor *m);
static void fullscreennotify(struct wl_listener *listener, void *data);
static void gpureset(struct wl_listener *listener, void *data);
static void handlesig(int signo);
static int hupin(int fd, uint32_t mask, void *data);
static void incnmaster(const Arg *arg);
static void inputdevice(struct wl_listener *listener, void *data);
static const Key *keybinding(uint32_t mods, xkb_keysym_t sym);
static void keypress(struct wl_listener *listener, void *data);
static void keypressmod(struct wl_listener *listener, void *data);
static int keyrepeat(void *data);
static void killclient(const Arg *arg);
static void locksession(struct wl_listener *listener, void *data);
static void mapnotify(struct wl_listener *listener, void *data);
static void maximizenotify(struct wl_listener *listener, void *data);
static int monocle(Monitor *m, uint32_t mask, PlaceClient place, void *data);
static void motionabsolute(struct wl_listener *listener, void *data);
static char **monoff(struct wlr_output *wlr_output);
static void movestack(const Arg *arg);
static void motionnotify(uint32_t time, struct wlr_input_device *device, double sx,
		double sy, double sx_unaccel, double sy_unaccel);
static void motionrelative(struct wl_listener *listener, void *data);
static void moveresize(const Arg *arg);
static void moveresizekb(const Arg *arg);
static void outputmgrapply(struct wl_listener *listener, void *data);
static void outputmgrapplyortest(struct wlr_output_configuration_v1 *config, int test);
static void outputmgrtest(struct wl_listener *listener, void *data);
static void pointerfocus(Client *c, LayerSurface *l, struct wlr_surface *surface,
		double sx, double sy, uint32_t time);
static void powermgrsetmode(struct wl_listener *listener, void *data);
static void quit(const Arg *arg);
static void reload(const Arg *arg);
static void noaction(const Arg *arg);
static void rendermon(struct wl_listener *listener, void *data);
static void requestdecorationmode(struct wl_listener *listener, void *data);
static void requeststartdrag(struct wl_listener *listener, void *data);
static void requestmonstate(struct wl_listener *listener, void *data);
static void resize(Client *c, struct wlr_box geo, int interact);
static void run(char *startup_cmd);
static void setcursor(struct wl_listener *listener, void *data);
static void setcursorshape(struct wl_listener *listener, void *data);
static void setfloating(Client *c, int floating);
static void setfullscreen(Client *c, int fullscreen);
static void setlayout(const Arg *arg);
static void setmfact(const Arg *arg);
static void setmon(Client *c, Monitor *m, uint32_t newtags);
static void setmonoff(struct wlr_output *wlr_output, int off);
static void setscale(const Arg *arg);
static void setpsel(struct wl_listener *listener, void *data);
static void setsel(struct wl_listener *listener, void *data);
static void setup(void);
static void spawn(const Arg *arg);
static void startdrag(struct wl_listener *listener, void *data);
static int statusin(int fd, unsigned int mask, void *data);
static void swipebegin(struct wl_listener *listener, void *data);
static void swipeend(struct wl_listener *listener, void *data);
static void swipeupdate(struct wl_listener *listener, void *data);
static void tag(const Arg *arg);
static void tagmon(const Arg *arg);
static int tile(Monitor *m, uint32_t mask, PlaceClient place, void *data);
static void togglebar(const Arg *arg);
static void togglefloating(const Arg *arg);
static void togglefullscreen(const Arg *arg);
static Scratchpad *scratchpad_by_name(const char *name);
static struct wlr_box scratchpadgeom(Monitor *m, Scratchpad *sp);
static void togglescratchpad(const Arg *arg);
static void toggletag(const Arg *arg);
static void toggleview(const Arg *arg);
static void unlocksession(struct wl_listener *listener, void *data);
static void unmaplayersurfacenotify(struct wl_listener *listener, void *data);
static void unmapnotify(struct wl_listener *listener, void *data);
static void updatemons(struct wl_listener *listener, void *data);
static void updatebar(Monitor *m);
static void updateextworkspaces(Monitor *m);
static void publishworkspaces(void);
static void workspacesfilepath(char *path, size_t size);
/* Set by cleanup(): destroying the clients there redraws the bars, which
 * would otherwise write publishworkspaces()'s file again once removed. */
static int workspaces_unpublished;
static void updatetitle(struct wl_listener *listener, void *data);
static void urgent(struct wl_listener *listener, void *data);
static void view(const Arg *arg);
static void viewshift(const Arg *arg);
static void virtualkeyboard(struct wl_listener *listener, void *data);
static void virtualpointer(struct wl_listener *listener, void *data);
static Monitor *xytomon(double x, double y);
static void xytonode(double x, double y, struct wlr_surface **psurface,
		Client **pc, LayerSurface **pl, double *nx, double *ny);
static void zoom(const Arg *arg);

/* variables */
static pid_t child_pid = -1;
static pid_t *autostart_pids; /* wasp.autostart -- see autostartexec()/cleanup()/handlesig() */
static size_t autostart_pids_len;
/* wasp: set by togglescratchpad() right before spawning a not-yet-running
 * slot, cleared by mapnotify() once it claims the matching client (or left
 * dangling if that process exits/crashes before ever mapping a surface --
 * rare, and the worst case is the *next* differently-named scratchpad's
 * freshly-spawned client getting mis-claimed if its app_id happens to
 * collide, not a crash). */
static const char *pending_scratchpad_name;
static const char *pending_scratchpad_appid;
static int locked;
static void *exclusive_focus;
static Client *focused_client;
struct OverviewCard {
	struct wlr_scene_tree *tree;
	struct wlr_scene_rect *outline;
	struct wlr_box box;
	int tag;
};
static struct {
	Monitor *mon;
	struct wlr_scene_tree *tree, *drag_preview;
	struct wlr_box drag_bounds;
	struct OverviewCard cards[3];
	size_t card_count;
	int selected, press_tag;
	Client *pressed;
	double press_x, press_y, scroll;
	bool dirty, dragging, buttons[KEY_MAX + 1];
} overview = { .press_tag = -1 };
static struct wl_display *dpy;
static struct wl_event_loop *event_loop;
static struct wlr_backend *backend;
static struct wlr_scene *scene;
static struct wlr_scene_tree *layers[NUM_LAYERS];
static struct wlr_scene_tree *drag_icon;
/* Map from ZWLR_LAYER_SHELL_* constants to Lyr* enum */
static const int layermap[] = { LyrBg, LyrBottom, LyrTop, LyrOverlay };
static struct wlr_renderer *drw;
static struct wlr_allocator *alloc;
static struct wlr_compositor *compositor;
static struct wl_listener new_overview_surface = { .notify = overview_new_surface };
static struct wlr_session *session;

static struct wlr_xdg_shell *xdg_shell;
static struct wlr_xdg_activation_v1 *activation;
static struct wlr_xdg_decoration_manager_v1 *xdg_decoration_mgr;
static struct wl_list clients; /* tiling order */
static struct wl_list fstack;  /* focus order */
static struct wl_list closing_clients; /* wasp: ClosingClient.link, see NOTES.md item 3 */
static struct wasp_curve animcurve[5]; /* wasp: indexed by AnimOpen/AnimClose/AnimMove/AnimTag, see init_anim_curves() */
/* wasp: last time rendermon() actually ticked animations, and a floor on
 * how often it will again (~120Hz) -- belt-and-braces against a runaway
 * reschedule_all_outputs()/frame-event loop on backends that don't pace
 * wlr_output_schedule_frame() to real vsync as tightly as DRM/KMS does
 * (observed under WLR_BACKENDS=wayland while testing this: tens of
 * thousands of ticks/sec, ~90%+ CPU, though the animation itself still
 * completed correctly since progress is wall-clock- not tick-count-based
 * -- see NOTES.md item 3). A no-op in practice on a real DRM session,
 * where natural vsync already keeps ticks well under this rate. */
#define ANIM_TICK_MIN_MS 8
static uint32_t last_anim_tick_ms;
static struct wlr_idle_notifier_v1 *idle_notifier;
static struct wlr_idle_inhibit_manager_v1 *idle_inhibit_mgr;
static struct wlr_layer_shell_v1 *layer_shell;
static struct wlr_output_manager_v1 *output_mgr;
static struct wlr_virtual_keyboard_manager_v1 *virtual_keyboard_mgr;
static struct wlr_virtual_pointer_manager_v1 *virtual_pointer_mgr;
static struct wlr_cursor_shape_manager_v1 *cursor_shape_mgr;
static struct wlr_output_power_manager_v1 *power_mgr;
static struct wlr_ext_workspace_manager_v1 *ext_workspace_mgr; /* wasp: see createmon()/updateextworkspaces() */

/* wasp: modern screen-capture protocol (NOTES.md item 9) -- per-window
 * capture (foreign_toplevel_list + ext_toplevel_capture_mgr) alongside
 * the legacy whole-output-only wlr-screencopy/wlr_export_dmabuf pair
 * (untouched, see setup()); ext_image_copy_capture_mgr backs *both* the
 * per-output and per-toplevel capture paths, so its new_session handler
 * (handle_image_copy_capture_new_session()) has to tell them apart
 * itself (via wlr_output_try_from_ext_image_capture_source_v1()) before
 * touching active_output_captures -- see that function's own comment.
 * active_output_captures is a global counter, not per-output (a known,
 * accepted v1 simplification -- see NOTES.md). */
static struct wlr_ext_foreign_toplevel_list_v1 *foreign_toplevel_list;
static struct wlr_ext_foreign_toplevel_image_capture_source_manager_v1 *ext_toplevel_capture_mgr;
static struct wlr_ext_image_copy_capture_manager_v1 *ext_image_copy_capture_mgr;
static int active_output_captures;

static struct wlr_pointer_constraints_v1 *pointer_constraints;
static struct wlr_relative_pointer_manager_v1 *relative_pointer_mgr;
static struct wlr_pointer_constraint_v1 *active_constraint;

static struct wlr_cursor *cursor;
static struct wlr_xcursor_manager *cursor_mgr;

/* Touchpad swipe gesture state -- accumulated across swipe_update events
 * between a swipe_begin and its matching swipe_end, then classified by
 * dominant axis + sign in swipeend(). See NOTES.md item 8. */
static double gesture_dx, gesture_dy;
static uint32_t gesture_fingers;

static struct wlr_scene_rect *root_bg;
static struct wlr_session_lock_manager_v1 *session_lock_mgr;
static struct wlr_scene_rect *locked_bg;
static struct wlr_session_lock_v1 *cur_lock;

static struct wlr_seat *seat;
static KeyboardGroup *kb_group;
static unsigned int cursor_mode;
static Client *grabc;
static int grabcx, grabcy; /* client-relative */

static struct wlr_output_layout *output_layout;
static struct wlr_box sgeom;
static struct wl_list mons;
static Monitor *selmon;
static struct wl_array offmons; /* char *, names of outputs turned off by clients */
static int consumed[KEY_MAX + 1];

static char stext[256];
static struct wl_event_source *status_event_source;
/* SIGHUP -> reload(): handlesig() only writes a byte to hup_pipe[1] (the one
 * async-signal-safe thing it can do); hupin() runs from the event loop and
 * does the real work. A pipe instead of wl_event_loop_add_signal() because
 * the latter blocks SIGHUP process-wide, and spawned clients would inherit
 * that blocked mask across exec. */
static int hup_pipe[2] = {-1, -1};

static const struct wlr_buffer_impl buffer_impl = {
    .destroy = bufdestroy,
    .begin_data_ptr_access = bufdatabegin,
    .end_data_ptr_access = bufdataend,
};

/* global event handlers */
static struct wl_listener backend_destroy = {.notify = backenddestroy};
static struct wl_listener cursor_axis = {.notify = axisnotify};
static struct wl_listener cursor_button = {.notify = buttonpress};
static struct wl_listener cursor_frame = {.notify = cursorframe};
static struct wl_listener cursor_motion = {.notify = motionrelative};
static struct wl_listener cursor_motion_absolute = {.notify = motionabsolute};
static struct wl_listener cursor_swipe_begin = {.notify = swipebegin};
static struct wl_listener cursor_swipe_update = {.notify = swipeupdate};
static struct wl_listener cursor_swipe_end = {.notify = swipeend};
static struct wl_listener gpu_reset = {.notify = gpureset};
static struct wl_listener layout_change = {.notify = updatemons};
static struct wl_listener new_idle_inhibitor = {.notify = createidleinhibitor};
static struct wl_listener new_input_device = {.notify = inputdevice};
static struct wl_listener new_virtual_keyboard = {.notify = virtualkeyboard};
static struct wl_listener new_virtual_pointer = {.notify = virtualpointer};
static struct wl_listener new_pointer_constraint = {.notify = createpointerconstraint};
static struct wl_listener new_output = {.notify = createmon};
static struct wl_listener new_xdg_toplevel = {.notify = createnotify};
static struct wl_listener new_xdg_popup = {.notify = createpopup};
static struct wl_listener new_xdg_decoration = {.notify = createdecoration};
static struct wl_listener new_layer_surface = {.notify = createlayersurface};
static struct wl_listener output_mgr_apply = {.notify = outputmgrapply};
static struct wl_listener output_mgr_test = {.notify = outputmgrtest};
static struct wl_listener output_power_mgr_set_mode = {.notify = powermgrsetmode};
static struct wl_listener ext_workspace_commit = {.notify = extworkspacecommit};
static struct wl_listener new_toplevel_capture_request = {.notify = handle_new_toplevel_capture_request};
static struct wl_listener image_copy_capture_new_session = {.notify = handle_image_copy_capture_new_session};
static struct wl_listener request_activate = {.notify = urgent};
static struct wl_listener request_cursor = {.notify = setcursor};
static struct wl_listener request_set_psel = {.notify = setpsel};
static struct wl_listener request_set_sel = {.notify = setsel};
static struct wl_listener request_set_cursor_shape = {.notify = setcursorshape};
static struct wl_listener request_start_drag = {.notify = requeststartdrag};
static struct wl_listener start_drag = {.notify = startdrag};
static struct wl_listener new_session_lock = {.notify = locksession};

#ifdef XWAYLAND
static void activatex11(struct wl_listener *listener, void *data);
static void associatex11(struct wl_listener *listener, void *data);
static void configurex11(struct wl_listener *listener, void *data);
static void createnotifyx11(struct wl_listener *listener, void *data);
static void dissociatex11(struct wl_listener *listener, void *data);
static void setgeometryx11(struct wl_listener *listener, void *data);
static void sethints(struct wl_listener *listener, void *data);
static void xwaylandready(struct wl_listener *listener, void *data);
static struct wl_listener new_xwayland_surface = {.notify = createnotifyx11};
static struct wl_listener xwayland_ready = {.notify = xwaylandready};
static struct wlr_xwayland *xwayland;
#endif

/* configuration, allows nested code to access above variables */
#include "config.h"

/* attempt to encapsulate suck into one file */
#include "client.h"

/* wasp: bridge for luaconfig.c, which builds Key entries out of parsed
 * config.lua data at runtime. It's a separate translation unit and can't
 * reach wasp.c's `static` action functions or the `layouts[]` table above
 * (just defined by config.h) directly, so it asks for them by name
 * instead. Add a line here for every action name config.lua's
 * `wasp.keys` entries are allowed to use -- see luaconfig.c's
 * build_key_arg() for how each one's `arg` gets filled in. */
static const struct { const char *name; ActionFn fn; } actiontable[] = {
	{ "spawn",            spawn },
	{ "spawn-terminal",   spawn },
	{ "spawn-menu",       spawn },
	{ "focusstack",       focusstack },
	{ "focusdir",         focusdir },
	{ "swapdir",          swapdir },
	{ "movestack",        movestack },
	{ "incnmaster",       incnmaster },
	{ "setmfact",         setmfact },
	{ "setscale",         setscale },
	{ "zoom",             zoom },
	{ "view",             view },
	{ "viewshift",        viewshift },
	{ "overview",         toggleoverview },
	{ "toggleview",       toggleview },
	{ "tag",              tag },
	{ "toggletag",        toggletag },
	{ "focusmon",         focusmon },
	{ "tagmon",           tagmon },
	{ "setlayout",        setlayout },
	{ "togglefloating",   togglefloating },
	{ "togglefullscreen", togglefullscreen },
	{ "togglebar",        togglebar },
	{ "toggle-scratchpad", togglescratchpad },
	{ "killclient",       killclient },
	{ "quit",             quit },
	{ "chvt",             chvt },
	{ "moveresizekb",     moveresizekb },
	{ "reload",           reload },
	{ "none",             noaction },
};

ActionFn
wasp_lookup_action(const char *name)
{
	size_t i;
	for (i = 0; i < LENGTH(actiontable); i++)
		if (!strcmp(actiontable[i].name, name))
			return actiontable[i].fn;
	return NULL;
}

const void *
wasp_layout_by_name(const char *name)
{
	if (!strcmp(name, "tile"))
		return &layouts[0];
	if (!strcmp(name, "floating"))
		return &layouts[1];
	if (!strcmp(name, "monocle"))
		return &layouts[2];
	if (!strcmp(name, "dwindle") || !strcmp(name, "fibonacci"))
		return &layouts[3];
	return NULL;
}

/* function implementations */
void
applybounds(Client *c, struct wlr_box *box, const struct wlr_box *bbox)
{
	/* set minimum client size to 1 */
	box->width = MAX(1 + 2 * (int)c->bw, box->width);
	box->height = MAX(1 + 2 * (int)c->bw, box->height);

	if (!c->isfullscreen) {
		struct wlr_box min = {0}, max = {0};
		client_get_size_hints(c, &max, &min);
		box->width = MAX(min.width + 2 * (int)c->bw, box->width);
		box->height = MAX(min.height + 2 * (int)c->bw, box->height);
		/* Some clients set their max size to INT_MAX, which does not violate the
		 * protocol but it's unnecesary, as they can set their max size to zero. */
		if (max.width > 0 && 2 * (int)c->bw <= INT_MAX - max.width) /* Checks for overflow */
			box->width = MIN(max.width + 2 * (int)c->bw, box->width);
		if (max.height > 0 && 2 * (int)c->bw <= INT_MAX - max.height) /* Checks for overflow */
			box->height = MIN(max.height + 2 * (int)c->bw, box->height);
	}

	if (box->x >= bbox->x + bbox->width)
		box->x = bbox->x + bbox->width - box->width;
	if (box->y >= bbox->y + bbox->height)
		box->y = bbox->y + bbox->height - box->height;
	if (box->x + box->width <= bbox->x)
		box->x = bbox->x;
	if (box->y + box->height <= bbox->y)
		box->y = bbox->y;
}

/* wasp: centered box of the given size within m's usable area -- shared by
 * applyrules()'s `center` rule field (below) and named scratchpads
 * (scratchpadgeom(), see togglescratchpad()), so there's exactly one
 * implementation of "center a window" rather than two independent ones. */
static struct wlr_box
centeredgeom(Monitor *m, int width, int height)
{
	struct wlr_box b;
	b.width = width;
	b.height = height;
	b.x = m->w.x + (m->w.width - width) / 2;
	b.y = m->w.y + (m->w.height - height) / 2;
	return b;
}

/* wasp: Wayland clients cannot ask for a position, so a new floating one
 * would stay at the layout's (0, 0), under the bar. Center it on its parent,
 * or on the monitor without one, inside the usable area. X11 clients that
 * chose a position keep it. */
static void
placefloating(Client *c, Client *p, int force)
{
	struct wlr_box b;
	Monitor *m = c->mon;

	if (!m || !c->isfloating || c->isfullscreen)
		return;
	if (!force && client_is_x11(c)
			&& (c->surface.xwayland->x > 0 || c->surface.xwayland->y > 0))
		return;
	b = centeredgeom(m, c->geom.width, c->geom.height);
	if (p && p->mon == m && VISIBLEON(p, m)) {
		b.x = p->geom.x + (p->geom.width - b.width) / 2;
		b.y = p->geom.y + (p->geom.height - b.height) / 2;
	}
	b.x = MAX(m->w.x, MIN(b.x, m->w.x + m->w.width - b.width));
	b.y = MAX(m->w.y, MIN(b.y, m->w.y + m->w.height - b.height));
	resize(c, b, 0);
}

void
applyrules(Client *c)
{
	/* rule matching */
	const char *appid, *title;
	uint32_t newtags = 0;
	int i, center = 0;
	Monitor *mon = selmon, *m;
	size_t ri;

	appid = client_get_appid(c);
	title = client_get_title(c);

	for (ri = 0; ri < nrules; ri++) {
		const Rule *r = &rules[ri];
		if ((!r->title || strstr(title, r->title))
				&& (!r->id || strstr(appid, r->id))) {
			c->isfloating = r->isfloating;
			center = r->center;
			newtags |= r->tags;
			c->shield_when_capture = r->shield_when_capture;
			i = 0;
			wl_list_for_each(m, &mons, link) {
				if (r->monitor == i++)
					mon = m;
			}
		}
	}

	c->isfloating |= client_is_float_type(c);
	setmon(c, mon, newtags);

	/* Center a floating, rule-matched client at its own requested size
	 * (c->geom is already populated by mapnotify() before applyrules()
	 * runs) on whichever monitor it landed on. The rule's `center` field
	 * only matters for an X11 client that chose its own position; the
	 * others are centered anyway. No effect on a tiled client --
	 * arrange() owns its position, not us. */
	placefloating(c, NULL, center);
}

/* wasp: animations (wasp.animations -- see NOTES.md item 3, luaconfig.h/.c
 * for the config side). MangoWC (mangowm/mango) is the reference
 * implementation this is modeled on: a wl_output frame-listener-driven
 * tween (see rendermon()) rather than a separate timer, cubic-bezier
 * easing baked to a lookup table, and -- for CLOSE, since the real Client
 * is freed synchronously on unmap -- a detached scene-graph snapshot that
 * outlives it just long enough to animate out (ClosingClient, above). */

static uint32_t
now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

static uint32_t
anim_duration(int action)
{
	switch (action) {
	/* type_open = "none" forces duration 0 here -- start_animation()'s
	 * existing !dur check already applies instantly in that case, same
	 * as animations_enable=false, so "none" genuinely skips the OPEN
	 * tween entirely (not just the zoom, still fading, which "none" and
	 * "fade" used to do identically -- open_animation_from() only ever
	 * branched on "zoom" vs anything-else). Matches type_close's own
	 * "none" (checked directly in init_closing_client()) for the same
	 * user-facing meaning on both sides. */
	case AnimOpen:  return strcmp(animtype_open, "none") ? animdur_open : 0;
	case AnimClose: return animdur_close;
	case AnimTag:   return animdur_tag;
	case AnimMove:  return animdur_move;
	default:        return 0;
	}
}

/* Bakes a cubic Bezier (x1,y1,x2,y2), endpoints pinned at (0,0)/(1,1) --
 * the same CSS cubic-bezier() convention MangoWC uses -- to ANIM_LUT_N
 * samples. x(t)/y(t) both come from the same parametric curve; ease()
 * below binary-searches the baked .x values to answer "what's y for this
 * x" (t, in [0,1]), since the Bezier isn't solvable for y(x) directly. */
static void
bake_curve(struct wasp_bezier bz, struct wasp_curve *out)
{
	int i;

	for (i = 0; i < ANIM_LUT_N; i++) {
		float t = (float)i / (float)(ANIM_LUT_N - 1);
		float mt = 1.0f - t;
		out->x[i] = 3*t*mt*mt*bz.x1 + 3*t*t*mt*bz.x2 + t*t*t;
		out->y[i] = 3*t*mt*mt*bz.y1 + 3*t*t*mt*bz.y2 + t*t*t;
	}
}

/* Called by luaconfig.c's load_animations() (declared in luaconfig.h)
 * every time wasp.animations is (re)loaded, including once unconditionally
 * from set_defaults() -- ease() below always needs a valid baked table,
 * even before/without a config.lua. */
void
init_anim_curves(void)
{
	bake_curve(animbz_open,  &animcurve[AnimOpen]);
	bake_curve(animbz_close, &animcurve[AnimClose]);
	bake_curve(animbz_move,  &animcurve[AnimMove]);
	bake_curve(animbz_tag,   &animcurve[AnimTag]);
}

/* p: linear progress in [0,1]. Returns the eased progress for the given
 * action's baked curve, also clamped to [0,1]. */
static float
ease(float p, int action)
{
	struct wasp_curve *curve;
	int lo, hi, mid;

	if (action < AnimOpen || action > AnimTag)
		return p;
	if (p <= 0.0f)
		return 0.0f;
	if (p >= 1.0f)
		return 1.0f;

	curve = &animcurve[action];
	lo = 0;
	hi = ANIM_LUT_N - 1;
	while (hi - lo > 1) {
		mid = (lo + hi) / 2;
		if (curve->x[mid] <= p)
			lo = mid;
		else
			hi = mid;
	}
	return curve->y[hi];
}

/* Shrinks b around its own center by ratio -- shared by OPEN/CLOSE's
 * "zoom" type. */
static struct wlr_box
zoom_box(struct wlr_box b, float ratio)
{
	struct wlr_box z = b;
	z.width = MAX(1, (int)(b.width * ratio));
	z.height = MAX(1, (int)(b.height * ratio));
	z.x = b.x + (b.width - z.width) / 2;
	z.y = b.y + (b.height - z.height) / 2;
	return z;
}

/* The box an OPEN tween starts from -- "fade": geometry unchanged (opacity-
 * only tween); "zoom": shrunk around center by animzoom_ratio. ("none" is
 * gated out by its caller before this is ever reached, see
 * start_animation().) */
static struct wlr_box
open_animation_from(Client *c)
{
	if (!strcmp(animtype_open, "zoom"))
		return zoom_box(c->geom, animzoom_ratio);
	return c->geom;
}

/* Returns `real` translated to just outside whichever monitor edge
 * animtag_direction names -- a TAG tween's off-screen initial (tag-in) or
 * target (tag-out).
 * Deliberately not applybounds() -- that clamps a box back onto the
 * monitor, the opposite of what an off-screen box needs. */
static struct wlr_box
tag_edge_box(Monitor *m, struct wlr_box real)
{
	struct wlr_box b = real;

	if (!strcmp(animtag_direction, "left"))
		b.x = m->m.x - real.width;
	else if (!strcmp(animtag_direction, "top"))
		b.y = m->m.y - real.height;
	else if (!strcmp(animtag_direction, "bottom"))
		b.y = m->m.y + m->m.height;
	else /* "right", default */
		b.x = m->m.x + m->m.width;
	return b;
}

/* Shared wlr_scene_node_for_each_buffer() iterator, used both for a live
 * client's own scene_surface (OPEN tween) and a ClosingClient's detached
 * snapshot tree (CLOSE tween). scale_x == scale_y == 1.0f skips the
 * resize call -- MOVE/TAG never change size (see apply_client_geom()'s
 * clip-only approach below) and never go through this at all, so this
 * only ever actually rescales for a "zoom" OPEN/CLOSE.
 *
 * Separate x/y factors, not one shared scale -- confirmed the hard way
 * (2026-08-14): a single factor applied to both axes is only right when
 * the tween's box keeps the same aspect ratio throughout, which a zoom
 * toward/from a disproportionately different final tiled slot (e.g. a
 * window that only *just* opened getting immediately re-tiled into a
 * differently-shaped slot by a third window arriving, still mid-zoom --
 * see start_animation()'s "resuming" note) does not; a single ratio
 * stretched the wrong axis, corrupting the image.
 *
 * wlr_scene_buffer_set_dest_size() takes *scene-graph* (logical) units,
 * not raw buffer pixels -- also confirmed the hard way: scaling from
 * buffer->buffer->width/height (the surface's *physical* pixel size,
 * which is buffer_scale times the logical size on any HiDPI/fractional-
 * scale output) instead of the logical size corrupted rendering entirely
 * at fractional output scale, while looking fine at scale 1.0, where
 * physical and logical happen to coincide and the bug is invisible.
 * wlr_surface_state.current.width/height (reached via
 * wlr_scene_surface_try_from_buffer()) is the correct,
 * buffer_scale-independent logical size wlroots itself uses -- but only
 * once the client has actually caught up and committed a buffer at (close
 * to) its target size. For OPEN specifically, that hasn't happened yet on
 * the earliest ticks: resize()'s real head already requested the target
 * size via client_set_size(), but current.width/height still reflects
 * whatever the client had committed *before* that (its own default
 * window size, e.g. a scratchpad's target being much larger than
 * alacritty's own default). Scaling from that stale, too-small size
 * shrank the content into a tiny corner of an already-full-size border
 * for as long as the client took to catch up -- confirmed live (2026-08-14,
 * a named scratchpad specifically): imperceptibly brief at output scale
 * 1.0 (client catches up almost immediately), clearly visible at 1.25
 * (the extra buffer_scale/fractional-scale negotiation round-trip before
 * the client's *correctly sized* buffer lands takes measurably longer).
 * ref_w/ref_h (when non-zero) sidestep this entirely: the caller passes
 * the tween's own already-known-correct target content size instead of
 * asking each buffer for its (possibly still-stale) current size, so the
 * "zoom" is always proportional to where the animation is *actually*
 * headed, buffer catch-up or not. 0,0 falls back to the natural
 * per-buffer size (used for CLOSE, snapshotting an already fully-settled,
 * already-correct live frame, where this staleness problem can't occur in
 * the first place) or a non-surface-backed buffer (e.g. a single-pixel
 * buffer, where physical/logical doesn't meaningfully differ anyway). */
struct wasp_buf_ctx { float scale_x, scale_y, opacity; int ref_w, ref_h; };

static void
scale_buffer_iter(struct wlr_scene_buffer *buffer, int sx, int sy, void *data)
{
	struct wasp_buf_ctx *ctx = data;
	struct wlr_scene_surface *ss;
	int nat_w, nat_h;

	if (!buffer->buffer)
		return;
	/* Always set dest_size explicitly, even for scale_x == scale_y ==
	 * 1.0f (previously skipped as "already natural size, don't touch") --
	 * confirmed the hard way (2026-08-14): resetting to (0,0)/"auto" at
	 * OPEN completion (see below) let a client whose buffer_scale hadn't
	 * (yet, or ever, in one nested test) caught up to the output's
	 * fractional scale render at its own natural-but-wrongly-scaled size
	 * again, undoing the correct explicit size the tween had been
	 * forcing throughout -- looked perfect for several frames, then
	 * visibly overflowed the border by ~25% (the configured 1.25 output
	 * scale, exactly) right as the animation finished and "let go." */
	if (ctx->ref_w && ctx->ref_h) {
		nat_w = ctx->ref_w;
		nat_h = ctx->ref_h;
	} else if ((ss = wlr_scene_surface_try_from_buffer(buffer))) {
		nat_w = ss->surface->current.width;
		nat_h = ss->surface->current.height;
	} else {
		nat_w = buffer->buffer->width;
		nat_h = buffer->buffer->height;
	}
	wlr_scene_buffer_set_dest_size(buffer,
			MAX(1, (int)(nat_w * ctx->scale_x)),
			MAX(1, (int)(nat_h * ctx->scale_y)));
	wlr_scene_buffer_set_opacity(buffer, ctx->opacity);
}

/* The scene-graph-writing tail of what resize() used to do unconditionally
 * -- generalized to an arbitrary (possibly mid-tween, interpolated) box
 * instead of always c->geom, so both the instant path and every animation
 * tick share one implementation. Position/size only -- no buffer rescale
 * here, just the plain, unclamped clip client_get_clip() itself already
 * always returned (same as upstream dwl's own resize() always used) --
 * NOT reclamped to vis's shrinking size. That reclamp was tried in an
 * earlier version of this code and was a real bug, not a cosmetic
 * simplification: client_get_clip()'s x/y come from the client's own
 * *committed* xdg_surface geometry, which mid-tween (before the client
 * has actually redrawn/recommitted at the new size following the one
 * real client_set_size() resize() already issued) can legitimately still
 * be the *previous* frame's -- clamping the clip's width/height to vis
 * while leaving that now-stale x/y untouched cropped a moving window into
 * a mismatched sliver of its own old content (looked like truncated/
 * ghosted text, not a clean shrink). A shrunk-looking MOVE/TAG tween box
 * (or a still-zooming OPEN one, before scale_buffer_iter's real
 * wlr_scene_buffer_set_dest_size rescale below catches up) may overflow
 * its own border rect for a frame or two instead -- much less jarring
 * than the truncation bug, and self-corrects within the tween's own
 * duration either way. */
/* wasp: rounds a client's actual surface/subsurface content to match its
 * border's own radius (NOTES.md item 7) -- popups (right-click menus,
 * tooltips) are deliberately excluded, matching scenefx's own tinywl.c
 * reference (output_configure_scene()) and MangoWC's buffer_set_effect().
 * v1 simplification, documented and deliberate: applies one *uniform*
 * radius to every non-popup buffer under a client, unlike ashwc's own
 * position-checked "only the buffer's true outer corners" refinement --
 * could in principle show a rounded corner on an inner subsurface
 * positioned exactly at a client's own corner, an unusual layout in
 * practice; revisit only if it turns out to actually matter. */
static void
radius_buffer_iter(struct wlr_scene_buffer *buffer, int sx, int sy, void *data)
{
	struct fx_corner_radii *radii = data;
	struct wlr_scene_surface *ss;

	if (!buffer->buffer)
		return;
	if ((ss = wlr_scene_surface_try_from_buffer(buffer))
			&& wlr_xdg_popup_try_from_wlr_surface(ss->surface))
		return;
	wlr_scene_buffer_set_corner_radii(buffer, *radii);
}

static void
apply_client_geom(Client *c, struct wlr_box vis)
{
	struct wlr_box clip;
	struct fx_corner_radii radii;

	wlr_scene_node_set_position(&c->scene->node, vis.x, vis.y);
	wlr_scene_node_set_position(&c->scene_surface->node, c->bw, c->bw);

	/* wasp: single full-size border rect (see the Client struct's own
	 * comment, NOTES.md item 7) -- sized to the whole outer box, a
	 * rounded hole (clipped_region) punched over the content sub-area
	 * so it shows through cleanly, corners matching. isfullscreen
	 * forces square corners (matches MangoWC's own behavior); radius 0
	 * (wasp.border.radius unset, the default) reproduces today's exact
	 * square-corner rendering either way. */
	radii = (c->isfullscreen || !border_radius)
			? corner_radii_none() : corner_radii_all((int)border_radius);
	wlr_scene_rect_set_size(c->border, vis.width, vis.height);
	wlr_scene_rect_set_corner_radii(c->border, radii);
	wlr_scene_rect_set_clipped_region(c->border, (struct clipped_region){
		.area = { (int)c->bw, (int)c->bw,
			vis.width - 2 * (int)c->bw, vis.height - 2 * (int)c->bw },
		.corners = radii,
	});
	wlr_scene_node_for_each_buffer(&c->scene_surface->node, radius_buffer_iter, &radii);

	/* wasp: per-window blur-behind (wasp.blur.enable, NOTES.md item 7) --
	 * same box/position/radii as the content itself (c->scene_surface),
	 * not the border-inclusive outer box -- it's meant to show through
	 * the content's own transparency, not sit under the border strip. */
	if (c->blur) {
		wlr_scene_node_set_position(&c->blur->node, (int)c->bw, (int)c->bw);
		wlr_scene_blur_set_size(c->blur,
				vis.width - 2 * (int)c->bw, vis.height - 2 * (int)c->bw);
		wlr_scene_blur_set_corner_radii(c->blur, radii);
	}

	client_get_clip(c, &clip);
	wlr_scene_subsurface_tree_set_clip(&c->scene_surface->node, &clip);

	/* wasp: keep a capture-time shield tracking this client through
	 * every real geometry write, animated (wasp.animations MOVE) or
	 * not -- see NOTES.md item 9. */
	sync_shield(c, vis);
}

/* wasp: modern screen-capture protocol + per-window capture privacy
 * (NOTES.md item 9). Engages/disengages/repositions c->shield (a solid
 * rect covering just this client's content area, same footprint as
 * scene_surface) so it exactly tracks whatever's currently the source
 * of truth for this client's on-screen box -- vis from
 * apply_client_geom() while animating/moving, c->geom from arrange()'s
 * instant-toggle branch and tagin()/tagout()'s own first synchronous
 * apply (their own subsequent animation ticks go through
 * apply_client_geom() like everything else). A no-op for unmanaged
 * clients (c->shield is only ever created for managed ones, see
 * mapnotify()). */
static void
sync_shield(Client *c, struct wlr_box vis)
{
	int want;

	if (!c->shield)
		return;

	/* c->scene->node.enabled, not VISIBLEON() -- a client mid-TAG-out
	 * (wasp.animations on) deliberately keeps that node enabled for its
	 * whole slide-out duration even though VISIBLEON() already reads
	 * false the instant the tag switch begins (see tagout()'s own
	 * comment) -- content is still genuinely on screen and capturable
	 * throughout that tween, so the shield has to stay engaged for it
	 * too, only disengaging once animate_client() actually disables the
	 * node on completion. */
	want = c->shield_when_capture && active_output_captures
			&& c->mon && c->scene->node.enabled;
	if (want) {
		/* c->shield is a child of c->scene, same as the border rects --
		 * position is relative to it (already at vis.x/vis.y), not
		 * absolute, matching border[1..3]'s own convention above. */
		wlr_scene_node_set_position(&c->shield->node, c->bw, c->bw);
		wlr_scene_rect_set_size(c->shield,
				vis.width - 2 * c->bw, vis.height - 2 * c->bw);
		wlr_scene_node_raise_to_top(&c->shield->node);
	}
	wlr_scene_node_set_enabled(&c->shield->node, want);
}

/* Called from resize() once its real head (bounds/geom/applybounds/
 * client_set_size, i.e. everything that talks to the client's own
 * protocol object) is done -- decides whether this relayout is applied
 * instantly (animations off, an interactive drag/keyboard-nudge, or a
 * zero duration) or animated, and arms/updates c->anim accordingly.
 * pending_action is a one-shot flag set by mapnotify()/tagin() *before*
 * this resize() call, so it's consumed (and cleared) here regardless of
 * which branch runs. */
static void
start_animation(Client *c)
{
	int had_pending = c->anim.pending_action != AnimNone;
	int action = c->anim.pending_action;
	int resuming;
	uint32_t dur;

	c->anim.pending_action = AnimNone;

	/* commitnotify() (pre-existing upstream dwl code, unrelated to
	 * animations) calls resize(c, c->geom, ...) on *every* surface
	 * commit, not just real relayouts -- for a client that redraws often
	 * (a terminal with live output, cursor blink, anything actually
	 * updating, this Claude Code terminal included), most of those calls
	 * carry a target identical to where this client already is, or is
	 * already animating toward. Without this check, each one would still
	 * fall through and (re)arm below, resetting time_started every time
	 * -- so a client committing faster than its own animation's duration
	 * could never actually reach the tween's own p >= 1.0, leaving it
	 * visibly stuck mid-fade/mid-move *indefinitely*, not just briefly.
	 * Only for an *unlabeled* call (no explicit OPEN/TAG pending_action)
	 * whose target genuinely hasn't changed -- a real OPEN/TAG trigger, or
	 * an actual relayout to a new box, still always (re)arms below, same
	 * as before.
	 *
	 * Gated on c != grabc (the client actually being interactively
	 * dragged/resized right now), not on `interact` -- confirmed the hard
	 * way (2026-08-14): commitnotify() itself passes
	 * `interact = c->isfloating && !c->isfullscreen` on *every* commit,
	 * unrelated to any real drag (it only picks resize()'s own bounding
	 * box, sgeom vs the monitor's usable area) -- gating on `interact`
	 * here meant this whole guard, and the tag_hide_after one right below
	 * it, silently never applied to any floating client, since every one
	 * of its commits looked like an "interactive" call. A named scratchpad
	 * (always floating) hidden with `toggle-scratchpad` reproduced this
	 * exactly: its own idle terminal's cursor-blink commit landed on the
	 * unconditional instant-apply path below, right after tagout() armed
	 * the hide, silently resetting running/tag_hide_after back to 0
	 * *without* ever disabling the scene node -- the window stayed fully
	 * visible and interactive (confirmed: typed into it, ran htop in it)
	 * forever, with no further animation ticks to ever correct it. */
	if (animations_enable && c != grabc && !had_pending) {
		struct wlr_box *settled;

		/* A client mid-TAG-out is a special case of the same problem:
		 * tagout() (arrange()) deliberately never touches c->geom (it
		 * stays the real, restorable position for whenever this tag is
		 * visible again -- see tagout()'s own comment), so it never
		 * equals c->anim.target (the off-screen box) while this is
		 * running -- the general check below would never catch it. Without
		 * this, a commitnotify()-driven resize() arriving mid-tag-out
		 * would still fall through, and start_animation() unconditionally
		 * setting c->anim.target = c->geom below would redirect the
		 * animation *back onto the visible on-screen box*, aborting the
		 * slide-out and leaving the window incorrectly visible on
		 * whatever tag is now active -- confirmed live (2026-08-14): a
		 * window's own *visual* presence following the user across tag
		 * switches it was never tagged onto, not the window's actual tags
		 * changing. */
		if (c->anim.running && c->anim.tag_hide_after)
			return;

		settled = c->anim.running ? &c->anim.target : &c->anim.current;
		if (settled->x == c->geom.x && settled->y == c->geom.y
				&& settled->width == c->geom.width && settled->height == c->geom.height)
			return;
	}

	resuming = c->anim.running
			&& (c->anim.action == AnimOpen || c->anim.action == AnimTag);

	/* A brand-new client's very first arrange() pass (its scene node
	 * starts disabled, from mapnotify()) looks, from arrange()'s own
	 * perspective, just like a tag-hidden client becoming visible again
	 * -- so tile()/dwindle()/monocle()'s relayout pass (or tagin()'s own
	 * direct call for a floating client) fires a *second*, unlabeled
	 * resize() right after the one that armed the OPEN tween above, to
	 * correct a client's placeholder placement into its real tiled slot.
	 * An unlabeled resize() (no pending_action) arriving mid-OPEN/TAG
	 * keeps that same action instead of falling back to a plain MOVE --
	 * only the target retargets, so the fade/zoom/slide isn't silently
	 * lost or restarted from scratch. */
	if (!action)
		action = resuming ? c->anim.action : AnimMove;
	dur = anim_duration(action);

	if (!animations_enable || c == grabc || !dur) {
		c->anim.running = 0;
		c->anim.tag_hide_after = 0;
		c->anim.action = AnimNone;
		c->anim.current = c->geom;
		apply_client_geom(c, c->geom);
		return;
	}

	if (action == AnimOpen)
		c->anim.initial = (!c->anim.running || c->anim.open_pending)
				? open_animation_from(c) : c->anim.current;
	else if (action == AnimTag && !c->anim.running)
		c->anim.initial = tag_edge_box(c->mon, c->geom);
	else
		c->anim.initial = c->anim.running ? c->anim.current : c->geom;

	c->anim.target = c->geom;
	c->anim.current = c->anim.initial;
	c->anim.action = action;
	c->anim.running = 1;
	c->anim.tag_hide_after = 0;
	c->anim.time_started = now_ms();
	c->anim.duration = dur;
	/* On a fresh OPEN, fade from the configured start. On a mid-tween
	 * retarget (resuming) -- e.g. a tile() correction right after
	 * mapnotify() armed this, which resets time_started just above and so
	 * would otherwise restart the eased progress at 0 -- fade from
	 * opacity_now (the last opacity actually applied) instead, exactly
	 * like initial/current above do for position, so it resumes smoothly
	 * instead of visibly snapping back down and re-fading. */
	if (action == AnimOpen) {
		c->anim.opacity_from = resuming ? c->anim.opacity_now : animfade_from_opacity;
		c->anim.opacity_to = 1.0f;
	}

	apply_client_geom(c, c->anim.current);
	if (action == AnimOpen) {
		struct wasp_buf_ctx ctx;
		ctx.scale_x = c->anim.target.width
				? (float)c->anim.current.width / (float)c->anim.target.width : 1.0f;
		ctx.scale_y = c->anim.target.height
				? (float)c->anim.current.height / (float)c->anim.target.height : 1.0f;
		ctx.opacity = c->anim.opacity_now = c->anim.opacity_from;
		ctx.ref_w = c->anim.target.width - 2 * (int)c->bw;
		ctx.ref_h = c->anim.target.height - 2 * (int)c->bw;
		wlr_scene_node_for_each_buffer(&c->scene_surface->node, scale_buffer_iter, &ctx);
	}
	reschedule_all_outputs();
}

/* Re-arms every enabled output's frame event -- the self-sustaining loop
 * that keeps rendermon() ticking animations every refresh for as long as
 * something is actually animating (rendermon() itself decides that, from
 * animate_client()/tick_closing_clients()'s own return values), and costs
 * nothing once nothing is. */
static void
reschedule_all_outputs(void)
{
	Monitor *m;

	wl_list_for_each(m, &mons, link) {
		if (m->wlr_output->enabled)
			wlr_output_schedule_frame(m->wlr_output);
	}
}

/* One tick of a single client's tween -- lerps initial->target through
 * ease(), applies it, and (for OPEN) the matching opacity/scale. Returns
 * whether this client needs another frame. */
static int
animate_client(Client *c)
{
	uint32_t elapsed;
	float p, e;
	struct wlr_box vis;

	if (!c->anim.running)
		return 0;

	/* This is a real tick (as opposed to the synchronous re-arms
	 * start_animation() itself may have already done, back to back,
	 * before rendermon() ever got a chance to call this) -- lock in
	 * whatever open_animation_from() last computed instead of letting a
	 * later arm keep recomputing it. See struct wasp_animation's own
	 * comment on open_pending. */
	c->anim.open_pending = 0;

	elapsed = now_ms() - c->anim.time_started;
	p = c->anim.duration ? (float)elapsed / (float)c->anim.duration : 1.0f;
	if (p > 1.0f)
		p = 1.0f;
	e = ease(p, c->anim.action);

	vis.x = c->anim.initial.x + (int)((c->anim.target.x - c->anim.initial.x) * e);
	vis.y = c->anim.initial.y + (int)((c->anim.target.y - c->anim.initial.y) * e);
	vis.width  = c->anim.initial.width  + (int)((c->anim.target.width  - c->anim.initial.width)  * e);
	vis.height = c->anim.initial.height + (int)((c->anim.target.height - c->anim.initial.height) * e);
	c->anim.current = vis;
	apply_client_geom(c, vis);

	if (c->anim.action == AnimOpen) {
		struct wasp_buf_ctx ctx;
		ctx.scale_x = c->anim.target.width ? (float)vis.width / (float)c->anim.target.width : 1.0f;
		ctx.scale_y = c->anim.target.height ? (float)vis.height / (float)c->anim.target.height : 1.0f;
		ctx.opacity = c->anim.opacity_now =
				c->anim.opacity_from + (c->anim.opacity_to - c->anim.opacity_from) * e;
		ctx.ref_w = c->anim.target.width - 2 * (int)c->bw;
		ctx.ref_h = c->anim.target.height - 2 * (int)c->bw;
		wlr_scene_node_for_each_buffer(&c->scene_surface->node, scale_buffer_iter, &ctx);
	}

	if (p < 1.0f)
		return 1;

	c->anim.running = 0;
	if (c->anim.action == AnimOpen) {
		/* Lock in the correct logical content size explicitly (scale
		 * 1.0, but still an explicit dest_size -- see scale_buffer_iter()'s
		 * own comment on why *not* resetting to "auto" here matters),
		 * rather than leaving it for a client whose buffer_scale may
		 * still not match the output's fractional scale to get wrong on
		 * its own. */
		struct wasp_buf_ctx ctx;
		ctx.scale_x = ctx.scale_y = 1.0f;
		ctx.opacity = 1.0f;
		ctx.ref_w = c->anim.target.width - 2 * (int)c->bw;
		ctx.ref_h = c->anim.target.height - 2 * (int)c->bw;
		wlr_scene_node_for_each_buffer(&c->scene_surface->node, scale_buffer_iter, &ctx);
	}
	if (c->anim.tag_hide_after) {
		wlr_scene_node_set_enabled(&c->scene->node, 0);
		c->anim.tag_hide_after = 0;
		/* wasp: the client is now genuinely off screen -- disengage its
		 * shield (if any) right away rather than waiting for a geometry
		 * write that may never come while it stays hidden. NOTES.md
		 * item 9. */
		sync_shield(c, c->geom);
	}
	c->anim.action = AnimNone;
	return 0;
}

/* Called from arrange()'s per-client visibility pass for a client newly
 * visible on the target tag (including the "reverses a still-running
 * tag-out" case -- see arrange()). Doesn't arm c->anim itself: sets
 * pending_action = AnimTag and lets the *next* resize() call (either
 * tile()/dwindle()/monocle()'s own pass later in this same arrange() call,
 * for a tiled client, or the explicit call below for one that isn't) pick
 * it up via start_animation()'s AnimTag/!running case, which computes the
 * actual off-screen starting box.
 *
 * A brand-new client's very first arrange() pass looks exactly like this
 * same "becoming visible" case (its scene node also starts disabled, from
 * mapnotify()) -- if it's already mid-OPEN (armed by mapnotify()'s own
 * pending_action before this ever runs), leave pending_action alone so
 * start_animation() keeps it OPEN instead of relabeling it TAG; enabling
 * the node is still correct and necessary either way, just nothing further
 * needs arming here. */
static void
tagin(Client *c, Monitor *m)
{
	wlr_scene_node_set_enabled(&c->scene->node, 1);
	client_set_suspended(c, 0);
	/* wasp: refresh shield state now (NOTES.md item 9) -- the resize()
	 * below (and the layout's own subsequent pass for a tiled client)
	 * will keep it in sync via apply_client_geom() from here on, but a
	 * client becoming visible needs its shield to engage/disengage
	 * right away too, not just on its next real geometry write. */
	sync_shield(c, c->geom);
	if (c->anim.running && c->anim.action == AnimOpen)
		return;
	c->anim.tag_hide_after = 0;
	c->anim.pending_action = AnimTag;
	if (c->isfloating || !m->lt[m->sellt]->arrange)
		resize(c, c->geom, 0);
}

/* Called from arrange() for a client leaving visibility on this monitor.
 * Unlike tagin(), arms c->anim directly -- tile()/dwindle()/monocle()
 * never call resize() on a now-invisible client, so nothing else would
 * ever start this tween. Deliberately leaves c->geom untouched (it's the
 * real, restorable position for whenever this tag becomes visible again)
 * and keeps the scene node *enabled* for the tween's whole duration --
 * only animate_client()'s tag_hide_after completion handling actually
 * disables it, which is what lets a rapid switch-away-then-back reverse
 * smoothly instead of popping (see arrange()). */
static void
tagout(Client *c, Monitor *m)
{
	c->anim.initial = c->anim.running ? c->anim.current : c->geom;
	c->anim.current = c->anim.initial;
	c->anim.target = tag_edge_box(m, c->geom);
	c->anim.action = AnimTag;
	c->anim.pending_action = AnimNone;
	c->anim.running = 1;
	c->anim.tag_hide_after = 1;
	c->anim.time_started = now_ms();
	c->anim.duration = anim_duration(AnimTag);
	client_set_suspended(c, 1);
	/* wasp: c->scene->node.enabled deliberately doesn't change here (see
	 * this function's own comment above) -- content is still on screen
	 * through the whole slide-out, so a shield that was already engaged
	 * stays engaged; this call only matters if shield_when_capture/
	 * active_output_captures somehow changed in the same tick this
	 * client started tagging out. Real disengagement happens where the
	 * node actually gets disabled, in animate_client()'s tag_hide_after
	 * completion handling. NOTES.md item 9. */
	sync_shield(c, c->geom);
	reschedule_all_outputs();
}

/* wlr_scene_node_for_each_buffer() gives sx/sy in absolute layout
 * coordinates -- ctx->ox/oy (the live client's own c->geom.x/y at
 * snapshot time) turns that back into a position relative to the new
 * detached tree, which is itself placed at that same layout position (see
 * init_closing_client()). */
struct snapshot_ctx { struct wlr_scene_tree *dst; int ox, oy; };

static void
snapshot_buffer_iter(struct wlr_scene_buffer *buffer, int sx, int sy, void *data)
{
	struct snapshot_ctx *ctx = data;
	struct wlr_scene_buffer *clone;

	if (!buffer->buffer)
		return;
	clone = wlr_scene_buffer_create(ctx->dst, buffer->buffer);
	wlr_scene_node_set_position(&clone->node, sx - ctx->ox, sy - ctx->oy);
	if (buffer->dst_width || buffer->dst_height)
		wlr_scene_buffer_set_dest_size(clone, buffer->dst_width, buffer->dst_height);
	wlr_scene_buffer_set_opacity(clone, buffer->opacity);
}

/* Snapshots c's live scene subtree (surface buffers + the 4 border rects)
 * into a new detached ClosingClient just before unmapnotify() destroys
 * the real one -- see NOTES.md item 3 for why a snapshot is needed at all
 * (nothing else survives an unmap to animate). A no-op (ordinary instant
 * destroy proceeds exactly as before) when animations/close animation are
 * off, or the client wasn't even visible to begin with. */
static void
init_closing_client(Client *c)
{
	ClosingClient *cc;
	struct snapshot_ctx ctx;
	struct wlr_scene_rect *r;

	if (!animations_enable || !animdur_close || !strcmp(animtype_close, "none")
			|| !c->mon || !VISIBLEON(c, c->mon))
		return;

	cc = ecalloc(1, sizeof(*cc));
	cc->tree = wlr_scene_tree_create(c->scene->node.parent);
	wlr_scene_node_set_position(&cc->tree->node, c->geom.x, c->geom.y);

	ctx.dst = cc->tree;
	ctx.ox = c->geom.x;
	ctx.oy = c->geom.y;
	wlr_scene_node_for_each_buffer(&c->scene_surface->node, snapshot_buffer_iter, &ctx);

	/* wasp: single border rect, not 4 strips (NOTES.md item 7) --
	 * corners/clipped_region cloned too, so a rounded border keeps
	 * showing rounded through the whole CLOSE tween, not just its
	 * width/height/color. */
	r = wlr_scene_rect_create(cc->tree,
			c->border->width, c->border->height, c->border->color);
	wlr_scene_node_set_position(&r->node, c->border->node.x, c->border->node.y);
	wlr_scene_rect_set_corner_radii(r, c->border->corners);
	wlr_scene_rect_set_clipped_region(r, c->border->clipped_region);
	/* c->blur (wasp.blur.enable) is deliberately NOT cloned here -- a
	 * blurred window's blur-behind just stops instantly at the moment
	 * it starts closing instead of shrinking/fading along with the rest
	 * of the CLOSE tween. A known, low-severity v1 simplification
	 * (confirmed live: no crash, no corruption, just an early cutoff of
	 * one visual layer) -- revisit only if it turns out to actually
	 * bother anyone in practice. */

	cc->from = c->geom;
	cc->to = !strcmp(animtype_close, "zoom") ? zoom_box(c->geom, animzoom_ratio) : c->geom;
	cc->time_started = now_ms();
	cc->duration = animdur_close;
	wl_list_insert(&closing_clients, &cc->link);
	reschedule_all_outputs();
}

/* Ticks every closing snapshot -- lerps position/size, fades opacity
 * toward 0, self-destructs (wlr_scene_node_destroy + free) once its tween
 * completes. Returns whether anything here still needs another frame. */
static int
tick_closing_clients(void)
{
	ClosingClient *cc, *tmp;
	int more = 0;

	wl_list_for_each_safe(cc, tmp, &closing_clients, link) {
		uint32_t elapsed = now_ms() - cc->time_started;
		float p = cc->duration ? (float)elapsed / (float)cc->duration : 1.0f;
		float e, scale;
		struct wasp_buf_ctx ctx;
		struct wlr_box b;

		if (p > 1.0f)
			p = 1.0f;
		e = ease(p, AnimClose);

		b.x = cc->from.x + (int)((cc->to.x - cc->from.x) * e);
		b.y = cc->from.y + (int)((cc->to.y - cc->from.y) * e);
		b.width  = cc->from.width  + (int)((cc->to.width  - cc->from.width)  * e);
		b.height = cc->from.height + (int)((cc->to.height - cc->from.height) * e);
		wlr_scene_node_set_position(&cc->tree->node, b.x, b.y);

		/* Safe to use one scale for both axes here (unlike OPEN's use of
		 * scale_buffer_iter) -- cc->to is always zoom_box(cc->from, ratio),
		 * which scales width/height by the exact same ratio, so the two
		 * axes stay proportional to each other at every point of the lerp,
		 * never a disproportionate tiled-relayout target like OPEN can
		 * hit. */
		scale = cc->from.width ? (float)b.width / (float)cc->from.width : 1.0f;
		ctx.scale_x = ctx.scale_y = scale;
		ctx.opacity = 1.0f - e;
		/* 0,0 -- per-buffer natural size is already correct here, unlike
		 * OPEN (see scale_buffer_iter()'s own comment): this snapshot was
		 * taken from an already fully-settled, already-correctly-sized
		 * live frame, nothing for a client to still be catching up on. */
		ctx.ref_w = ctx.ref_h = 0;
		wlr_scene_node_for_each_buffer(&cc->tree->node, scale_buffer_iter, &ctx);

		if (p >= 1.0f) {
			wlr_scene_node_destroy(&cc->tree->node);
			wl_list_remove(&cc->link);
			free(cc);
		} else {
			more = 1;
		}
	}
	return more;
}

/* wasp: modern screen-capture protocol + per-window capture privacy
 * (NOTES.md item 9). A flagged client's own single-window capture
 * request is refused outright -- the request is simply never accepted,
 * so the requesting client gets nothing rather than a shielded/blank
 * frame, same choice MangoWC makes. Otherwise lazily creates this
 * client's capture_source the first time it's actually needed (event_loop/
 * alloc/drw are all existing wasp.c globals, set well before setup()
 * reaches the manager-creation calls that wire this handler up). */
static void
handle_new_toplevel_capture_request(struct wl_listener *listener, void *data)
{
	struct wlr_ext_foreign_toplevel_image_capture_source_manager_v1_request *request = data;
	Client *c = request->toplevel_handle->data;

	if (!c || c->shield_when_capture)
		return;

	if (!c->capture_source && c->capture_scene)
		c->capture_source = wlr_ext_image_capture_source_v1_create_with_scene_node(
				&c->capture_scene->tree.node, event_loop, alloc, drw);
	if (!c->capture_source)
		return;

	wlr_ext_foreign_toplevel_image_capture_source_manager_v1_request_accept(
			request, c->capture_source);
}

/* wasp: allocated per live whole-output capture session (see
 * handle_image_copy_capture_new_session() below) purely to get a place
 * to hang a self-removing destroy listener off of -- active_output_captures
 * is the only state that actually matters, nothing else needs tracking
 * per session. NOTES.md item 9. */
struct capture_session_tracker {
	struct wl_listener destroy;
};

static void
handle_image_copy_capture_session_destroy(struct wl_listener *listener, void *data)
{
	struct capture_session_tracker *tracker =
			wl_container_of(listener, tracker, destroy);
	Client *c;

	active_output_captures--;
	wl_list_remove(&tracker->destroy.link);
	free(tracker);

	wl_list_for_each(c, &clients, link)
		sync_shield(c, c->geom);
}

/* Backs *both* wlr_ext_output_image_capture_source_manager_v1's whole-
 * output sessions and wlr_ext_foreign_toplevel_image_capture_source_manager_v1's
 * single-window ones -- the two share this one manager/signal downstream
 * of whichever source created the session, so this handler has to tell
 * them apart itself before touching active_output_captures. Confirmed
 * via wlr_output_try_from_ext_image_capture_source_v1()'s own doc
 * comment: returns NULL for a source that isn't output-backed. This is
 * a deliberate narrowing from MangoWC's own equivalent (`mango.c`,
 * `handle_iamge_copy_capture_new_session()`), which engages a
 * shield_when_capture window's shield on *any* capture session at all,
 * including someone else's single, unrelated window -- confirmed with
 * Daniel (2026-08-15) that only genuine whole-output sessions should
 * count for wasp. */
static void
handle_image_copy_capture_new_session(struct wl_listener *listener, void *data)
{
	struct wlr_ext_image_copy_capture_session_v1 *capture_session = data;
	struct capture_session_tracker *tracker;
	Client *c;

	if (!wlr_output_try_from_ext_image_capture_source_v1(capture_session->source))
		return;

	tracker = ecalloc(1, sizeof(*tracker));
	tracker->destroy.notify = handle_image_copy_capture_session_destroy;
	wl_signal_add(&capture_session->events.destroy, &tracker->destroy);

	active_output_captures++;
	wl_list_for_each(c, &clients, link)
		sync_shield(c, c->geom);
}

static void
place_client(Client *c, struct wlr_box box, void *data)
{
	resize(c, box, 0);
}

void
arrange(Monitor *m)
{
	Client *c;

	if (!m->wlr_output->enabled)
		return;

	overview_damage(m);
	/* wasp: animated tag-switch (wasp.animations) replaces the plain
	 * enabled/suspended toggle with tagin()/tagout() when on -- see their
	 * own comments, and NOTES.md item 3. Reading c->scene->node.enabled
	 * *before* this loop touches it doubles as "was this client visible,
	 * or still mid-slide-out a moment ago": a tag-out tween deliberately
	 * keeps the node enabled for its whole duration, so a switch-away-
	 * then-back before it finishes lands back in the tagin() branch
	 * (via anim.tag_hide_after) and reverses smoothly instead of popping. */
	wl_list_for_each(c, &clients, link) {
		int vis;
		bool fullscreen_layer;

		if (c->mon != m)
			continue;
		vis = VISIBLEON(c, m);
		fullscreen_layer = c->scene->node.parent == layers[LyrFS];
		if (!animations_enable || !animdur_tag || fullscreen_layer) {
			wlr_scene_node_set_enabled(&c->scene->node, vis);
			client_set_suspended(c, !vis);
			/* Fullscreen windows and their dialogs must remain on their
			 * own output when a tag switch changes visibility. */
			if (fullscreen_layer && c->anim.action == AnimTag) {
				c->anim = (struct wasp_animation){ .current = c->geom };
				apply_client_geom(c, c->geom);
			}
			/* wasp: no animation tween will ever tick apply_client_geom()
			 * for this client to refresh its shield, so do it here
			 * directly -- NOTES.md item 9. */
			sync_shield(c, c->geom);
			continue;
		}
		if (vis && (!c->scene->node.enabled || c->anim.tag_hide_after))
			tagin(c, m);
		else if (!vis && c->scene->node.enabled && !c->anim.tag_hide_after)
			tagout(c, m);
		else if (!vis && !c->scene->node.enabled)
			client_set_suspended(c, 1);
	}

	wlr_scene_node_set_enabled(&m->fullscreen_bg->node,
			(c = focustop(m)) && c->isfullscreen);

	strncpy(m->ltsymbol, m->lt[m->sellt]->symbol, sizeof(m->ltsymbol));

	/* We move all clients (except fullscreen and unmanaged) to LyrTile while
	 * in floating layout to avoid "real" floating clients be always on top */
	wl_list_for_each(c, &clients, link) {
		if (c->mon != m || c->scene->node.parent == layers[LyrFS])
			continue;

		wlr_scene_node_reparent(&c->scene->node,
				(!m->lt[m->sellt]->arrange && c->isfloating)
						? layers[LyrTile]
						: (m->lt[m->sellt]->arrange && c->isfloating)
								? layers[LyrFloat]
								: c->scene->node.parent);
	}

	if (m->lt[m->sellt]->arrange) {
		int n = m->lt[m->sellt]->arrange(m, m->tagset[m->seltags], place_client, NULL);
		if (m->lt[m->sellt]->arrange == monocle) {
			if (n)
				snprintf(m->ltsymbol, LENGTH(m->ltsymbol), "[%d]", n);
			if ((c = focustop(m)))
				wlr_scene_node_raise_to_top(&c->scene->node);
		}
	}
	motionnotify(0, NULL, 0, 0, 0, 0);
	checkidleinhibitor(NULL);
}

void
arrangelayer(Monitor *m, struct wl_list *list, struct wlr_box *usable_area, int exclusive)
{
	LayerSurface *l;
	struct wlr_box full_area = m->m;

	wl_list_for_each(l, list, link) {
		struct wlr_layer_surface_v1 *layer_surface = l->layer_surface;

		if (!layer_surface->initialized)
			continue;

		if (exclusive != (layer_surface->current.exclusive_zone > 0))
			continue;

		wlr_scene_layer_surface_v1_configure(l->scene_layer, &full_area, usable_area);
		wlr_scene_node_set_position(&l->popups->node, l->scene->node.x, l->scene->node.y);
	}
}

void
arrangelayers(Monitor *m)
{
	int i;
	struct wlr_box usable_area = m->m;
	LayerSurface *l;
	uint32_t layers_above_shell[] = {
		ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY,
		ZWLR_LAYER_SHELL_V1_LAYER_TOP,
	};
	if (!m->wlr_output->enabled)
		return;

	if (m->scene_buffer->node.enabled) {
		usable_area.height -= m->b.real_height;
		usable_area.y += topbar ? m->b.real_height : 0;
	}

	/* Arrange exclusive surfaces from top->bottom */
	for (i = 3; i >= 0; i--)
		arrangelayer(m, &m->layers[i], &usable_area, 1);

	if (!wlr_box_equal(&usable_area, &m->w)) {
		m->w = usable_area;
		arrange(m);
	}

	/* Arrange non-exclusive surfaces from top->bottom */
	for (i = 3; i >= 0; i--)
		arrangelayer(m, &m->layers[i], &usable_area, 0);

	/* Find topmost keyboard interactive layer that has indicated it wants
	 * exclusive access to the keyboard, if such a layer exists */
	for (i = 0; i < (int)LENGTH(layers_above_shell); i++) {
		wl_list_for_each_reverse(l, &m->layers[layers_above_shell[i]], link) {
			if (locked ||
					l->layer_surface->current.keyboard_interactive != ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE ||
					!l->mapped)
				continue;
			/* Deactivate the focused client. */
			focusclient(NULL, 0);
			exclusive_focus = l;
			client_notify_enter(l->layer_surface->surface, wlr_seat_get_keyboard(seat));
			return;
		}
	}
}

void
autostartexec(void)
{
	/* wasp.autostart in config.lua -- an array of argv arrays, parsed by
	 * luaconfig.c's load_autostart() into the `autostart`/`nautostart`
	 * globals (same NULL-terminated-argv shape as termcmd/menucmd, one
	 * level up). Adapted from dwl-patches' autostart patch: fork+execvp
	 * each one directly (no shell), track pids so cleanup() can ask them
	 * to exit too instead of leaving them orphaned. Called once at real
	 * startup (see run()) -- NOT part of reload()'s config.lua re-read,
	 * or every hot-reload would respawn everything all over again. */
	size_t i;

	if (!autostart || nautostart == 0)
		return;

	autostart_pids = calloc(nautostart, sizeof(pid_t));
	if (!autostart_pids)
		return;
	autostart_pids_len = nautostart;

	for (i = 0; i < nautostart; i++) {
		if ((autostart_pids[i] = fork()) == 0) {
			/* Don't inherit wasp's stdin: it's the read end of the
			 * statusbar pipe (see scripts/wasp-session), and a
			 * child holding it open keeps the pipe from breaking
			 * when wasp dies, so the statusbar never exits. Same
			 * as spawn(). */
			close(STDIN_FILENO);
			open("/dev/null", O_RDWR);
			setsid();
			execvp(autostart[i][0], (char *const *)autostart[i]);
			die("wasp: autostart execvp %s:", autostart[i][0]);
		}
	}
}

void
axisnotify(struct wl_listener *listener, void *data)
{
	/* This event is forwarded by the cursor when a pointer emits an axis event,
	 * for example when you move the scroll wheel. */
	struct wlr_pointer_axis_event *event = data;
	static int32_t notch[2]; /* per orientation, in 120ths of a notch */
	struct wlr_keyboard *keyboard;
	uint32_t mods;
	unsigned int adir;
	size_t ai;

	wlr_idle_notifier_v1_notify_activity(idle_notifier, seat);

	if (overview.mon) {
		if (event->orientation == WL_POINTER_AXIS_VERTICAL_SCROLL) {
			double amount = event->delta_discrete ? event->delta_discrete / 120.0 : event->delta / 40.0;
			if (amount * overview.scroll < 0)
				overview.scroll = 0;
			overview.scroll += amount;
			overview_select(overview.selected + (int)overview.scroll);
			overview.scroll = fmod(overview.scroll, 1.0);
		}
		return;
	}

	/* wasp: only a real wheel runs wasp.wheel bindings, once per notch.
	 * delta_discrete is in 120ths of a notch, which high-resolution wheels
	 * split over several events, and touchpad (continuous) scrolling would
	 * otherwise run a binding dozens of times per swipe. */
	if (!locked && event->delta_discrete
			&& (event->source == WL_POINTER_AXIS_SOURCE_WHEEL
				|| event->source == WL_POINTER_AXIS_SOURCE_WHEEL_TILT)) {
		if (event->orientation == WL_POINTER_AXIS_VERTICAL_SCROLL)
			adir = event->delta_discrete > 0 ? AxisDown : AxisUp;
		else
			adir = event->delta_discrete > 0 ? AxisRight : AxisLeft;
		keyboard = wlr_seat_get_keyboard(seat);
		mods = keyboard ? wlr_keyboard_get_modifiers(keyboard) : 0;
		for (ai = 0; ai < naxes; ai++) {
			const Axis *a = &axes[ai];
			int32_t *n = &notch[event->orientation == WL_POINTER_AXIS_VERTICAL_SCROLL];
			if (CLEANMASK(mods) != CLEANMASK(a->mod) || adir != a->dir || !a->func)
				continue;
			if ((*n > 0) != (event->delta_discrete > 0))
				*n = 0; /* direction changed mid-notch */
			*n += event->delta_discrete;
			if (abs(*n) >= 120) {
				*n %= 120;
				a->func(&a->arg);
			}
			return;
		}
	}

	/* Notify the client with pointer focus of the axis event. */
	wlr_seat_pointer_notify_axis(seat,
			event->time_msec, event->orientation, event->delta,
			event->delta_discrete, event->source, event->relative_direction);
}

void
backenddestroy(struct wl_listener *listener, void *data)
{
	/* The backend went away on its own: seatd stopped (e.g. on reboot), or the
	 * parent compositor quit when running nested. wlroots asserts that nobody
	 * is still listening once this returns, so detach here and exit cleanly.
	 * The links are reinitialized because cleanuplisteners() removes them again. */
	wl_list_remove(&backend_destroy.link);
	wl_list_init(&backend_destroy.link);
	wl_list_remove(&new_input_device.link);
	wl_list_init(&new_input_device.link);
	wl_list_remove(&new_output.link);
	wl_list_init(&new_output.link);

	/* Both are freed by wlroots; cleanup() must not destroy the backend twice */
	backend = NULL;
	session = NULL;
	wl_display_terminate(dpy);
}

bool
baracceptsinput(struct wlr_scene_buffer *buffer, double *sx, double *sy)
{
	return true;
}

void
bufdestroy(struct wlr_buffer *wlr_buffer)
{
	Buffer *buf = wl_container_of(wlr_buffer, buf, base);
	if (buf->busy)
		wl_list_remove(&buf->release.link);
	drwl_image_destroy(buf->image);
	free(buf);
}

bool
bufdatabegin(struct wlr_buffer *wlr_buffer, uint32_t flags,
		void **data, uint32_t *format, size_t *stride)
{
	Buffer *buf = wl_container_of(wlr_buffer, buf, base);

	if (flags & WLR_BUFFER_DATA_PTR_ACCESS_WRITE) return false;

	*data   = buf->data;
	*stride = wlr_buffer->width * 4;
	*format = DRM_FORMAT_ARGB8888;

	return true;
}

void
bufdataend(struct wlr_buffer *wlr_buffer)
{
}

Buffer *
bufmon(Monitor *m)
{
	size_t i;
	Buffer *buf = NULL;

	for (i = 0; i < LENGTH(m->pool); i++) {
		if (m->pool[i]) {
			if (m->pool[i]->busy)
				continue;
			buf = m->pool[i];
			break;
		}

		buf = ecalloc(1, sizeof(Buffer) + (m->b.width * 4 * m->b.height));
		buf->image = drwl_image_create(NULL, m->b.width, m->b.height, buf->data);
		wlr_buffer_init(&buf->base, &buffer_impl, m->b.width, m->b.height);
		m->pool[i] = buf;
		break;
	}
	if (!buf)
		return NULL;

	buf->busy = true;
	LISTEN(&buf->base.events.release, &buf->release, bufrelease);
	wlr_buffer_lock(&buf->base);
	drwl_setimage(m->drw, buf->image);
	return buf;
}

void
bufrelease(struct wl_listener *listener, void *data)
{
	Buffer *buf = wl_container_of(listener, buf, release);
	buf->busy = false;
	wl_list_remove(&buf->release.link);
}

void
buttonpress(struct wl_listener *listener, void *data)
{
	unsigned int i = 0, x = 0;
	double cx;
	unsigned int click;
	struct wlr_pointer_button_event *event = data;
	struct wlr_keyboard *keyboard;
	struct wlr_scene_node *node;
	struct wlr_scene_buffer *buffer;
	uint32_t mods;
	Arg arg = {0};
	Client *c;
	LayerSurface *l = NULL;
	const Button *b;

	wlr_idle_notifier_v1_notify_activity(idle_notifier, seat);

	if (overview_button(event->button, event->state == WL_POINTER_BUTTON_STATE_PRESSED))
		return;

	click = ClkRoot;
	xytonode(cursor->x, cursor->y, NULL, &c, NULL, NULL, NULL);
	if (c)
		click = ClkClient;

	switch (event->state) {
	case WL_POINTER_BUTTON_STATE_PRESSED:
		cursor_mode = CurPressed;
		selmon = xytomon(cursor->x, cursor->y);
		if (locked)
			break;

		if (!c && !exclusive_focus &&
			(node = wlr_scene_node_at(&layers[LyrBottom]->node, cursor->x, cursor->y, NULL, NULL)) &&
			(buffer = wlr_scene_buffer_from_node(node)) && buffer == selmon->scene_buffer) {
			cx = (cursor->x - selmon->m.x) * selmon->wlr_output->scale;
			do
				x += TEXTW(selmon, tags[i]);
			while (cx >= x && ++i < LENGTH(tags));
			if (i < LENGTH(tags)) {
				click = ClkTagBar;
				arg.ui = 1 << i;
			} else if (cx < x + TEXTW(selmon, selmon->ltsymbol))
				click = ClkLtSymbol;
			else if (cx > selmon->b.width - (TEXTW(selmon, stext) - selmon->lrpad + 2)) {
				click = ClkStatus;
			} else
				click = ClkTitle;
		}

		/* Change focus if the button was _pressed_ over a client
		   or a layer surface with on-demand keyboard interactivity */
		xytonode(cursor->x, cursor->y, NULL, &c, &l, NULL, NULL);
		if (click == ClkClient && (!client_is_unmanaged(c) || client_wants_focus(c))) {
			focusclient(c, 1);
		} else if (l && l->layer_surface->current.keyboard_interactive) {
			focusclient(NULL, 0);
			client_notify_enter(l->layer_surface->surface, wlr_seat_get_keyboard(seat));
		}

		keyboard = wlr_seat_get_keyboard(seat);
		mods = keyboard ? wlr_keyboard_get_modifiers(keyboard) : 0;
		for (b = buttons; b < END(buttons); b++) {
			if (CLEANMASK(mods) == CLEANMASK(b->mod) && event->button == b->button && click == b->click && b->func) {
				b->func(click == ClkTagBar && b->arg.i == 0 ? &arg : &b->arg);
				return;
			}
		}
		break;
	case WL_POINTER_BUTTON_STATE_RELEASED:
		/* If you released any buttons, we exit interactive move/resize mode. */
		if (!locked && cursor_mode != CurNormal && cursor_mode != CurPressed) {
			cursor_mode = CurNormal;
			/* Update the cursor */
			wlr_seat_pointer_clear_focus(seat);
			motionnotify(0, NULL, 0, 0, 0, 0);
			/* Drop the window off on its new monitor */
			selmon = xytomon(cursor->x, cursor->y);
			setmon(grabc, selmon, 0);
			grabc = NULL;
			return;
		}
		cursor_mode = CurNormal;
		break;
	}
	/* If the event wasn't handled by the compositor, notify the client with
	 * pointer focus that a button press has occurred */
	wlr_seat_pointer_notify_button(seat,
			event->time_msec, event->button, event->state);
}

void
chvt(const Arg *arg)
{
	wlr_session_change_vt(session, arg->ui);
}

void
checkidleinhibitor(struct wlr_surface *exclude)
{
	int inhibited = 0, unused_lx, unused_ly;
	struct wlr_idle_inhibitor_v1 *inhibitor;
	wl_list_for_each(inhibitor, &idle_inhibit_mgr->inhibitors, link) {
		struct wlr_surface *surface = wlr_surface_get_root_surface(inhibitor->surface);
		struct wlr_scene_tree *tree = surface->data;
		if (exclude != surface && (bypass_surface_visibility || (!tree
				|| wlr_scene_node_coords(&tree->node, &unused_lx, &unused_ly)))) {
			inhibited = 1;
			break;
		}
	}

	wlr_idle_notifier_v1_set_inhibited(idle_notifier, inhibited);
}

void
cleanup(void)
{
	char **name;
	char workspaces[PATH_MAX];

	/* wasp: bars must not read a stale publishworkspaces() file. */
	workspaces_unpublished = 1;
	workspacesfilepath(workspaces, sizeof(workspaces));
	if (workspaces[0])
		unlink(workspaces);

	overview_dismiss();
	wl_list_remove(&new_overview_surface.link);
	cleanuplisteners();
#ifdef XWAYLAND
	wlr_xwayland_destroy(xwayland);
	xwayland = NULL;
#endif
	wl_display_destroy_clients(dpy);

	if (autostart_pids) {
		size_t i;
		for (i = 0; i < autostart_pids_len; i++) {
			if (autostart_pids[i] > 0) {
				/* negative pid == kill the whole process group, not just
				 * the direct child -- autostartexec() setsid()s each one,
				 * so this also reaches anything *it* spawned (e.g. a
				 * "sh -c ..." entry's own children), same convention
				 * run()'s child_pid cleanup already uses below. A plain
				 * kill(pid, ...) would leave those orphaned. */
				kill(-autostart_pids[i], SIGTERM);
				waitpid(autostart_pids[i], NULL, 0);
			}
		}
	}

	if (child_pid > 0) {
		kill(-child_pid, SIGTERM);
		waitpid(child_pid, NULL, 0);
	}
	wlr_xcursor_manager_destroy(cursor_mgr);

	destroykeyboardgroup(&kb_group->destroy, NULL);

	/* If it's not destroyed manually, it will cause a use-after-free of wlr_seat.
	 * Destroy it until it's fixed on the wlroots side */
	wlr_backend_destroy(backend);

	wl_array_for_each(name, &offmons)
		free(*name);
	wl_array_release(&offmons);

	wl_display_destroy(dpy);
	/* Destroy after the wayland display (when the monitors are already destroyed)
	   to avoid destroying them with an invalid scene output. */
	wlr_scene_node_destroy(&scene->tree.node);

	drwl_fini();
}

void
cleanupmon(struct wl_listener *listener, void *data)
{
	Monitor *m = wl_container_of(listener, m, destroy);
	LayerSurface *l, *tmp;
	size_t i;

	if (overview.mon == m)
		overview_dismiss();

	/* m->layers[i] are intentionally not unlinked */
	for (i = 0; i < LENGTH(m->layers); i++) {
		wl_list_for_each_safe(l, tmp, &m->layers[i], link)
			wlr_layer_surface_v1_destroy(l->layer_surface);
	}

	for (i = 0; i < LENGTH(m->pool); i++)
		wlr_buffer_drop(&m->pool[i]->base);

	drwl_setimage(m->drw, NULL);
	drwl_destroy(m->drw);

	wl_list_remove(&m->destroy.link);
	wl_list_remove(&m->frame.link);
	wl_list_remove(&m->link);
	wl_list_remove(&m->request_state.link);
	if (m->lock_surface)
		destroylocksurface(&m->destroy_lock_surface, NULL);
	m->wlr_output->data = NULL;
	wlr_output_layout_remove(output_layout, m->wlr_output);
	wlr_scene_output_destroy(m->scene_output);

	closemon(m);
	wlr_scene_node_destroy(&m->fullscreen_bg->node);
	if (m->blur)
		wlr_scene_node_destroy(&m->blur->node);
	wlr_scene_node_destroy(&m->scene_buffer->node);

	if (m->ext_workspaces) {
		for (i = 0; i < LENGTH(tags); i++) {
			free(m->ext_workspaces[i]->data); /* the ExtWorkspaceTag */
			wlr_ext_workspace_handle_v1_destroy(m->ext_workspaces[i]);
		}
		free(m->ext_workspaces);
	}
	if (m->ext_group)
		wlr_ext_workspace_group_handle_v1_destroy(m->ext_group);

	free(m);
}

void
cleanuplisteners(void)
{
	wl_list_remove(&backend_destroy.link);
	wl_list_remove(&cursor_axis.link);
	wl_list_remove(&cursor_button.link);
	wl_list_remove(&cursor_frame.link);
	wl_list_remove(&cursor_motion.link);
	wl_list_remove(&cursor_motion_absolute.link);
	wl_list_remove(&cursor_swipe_begin.link);
	wl_list_remove(&cursor_swipe_update.link);
	wl_list_remove(&cursor_swipe_end.link);
	wl_list_remove(&gpu_reset.link);
	wl_list_remove(&new_idle_inhibitor.link);
	wl_list_remove(&layout_change.link);
	wl_list_remove(&new_input_device.link);
	wl_list_remove(&new_virtual_keyboard.link);
	wl_list_remove(&new_virtual_pointer.link);
	wl_list_remove(&new_pointer_constraint.link);
	wl_list_remove(&new_output.link);
	wl_list_remove(&new_xdg_toplevel.link);
	wl_list_remove(&new_xdg_decoration.link);
	wl_list_remove(&new_xdg_popup.link);
	wl_list_remove(&new_layer_surface.link);
	wl_list_remove(&output_mgr_apply.link);
	wl_list_remove(&output_mgr_test.link);
	wl_list_remove(&output_power_mgr_set_mode.link);
	if (ext_workspace_mgr)
		wl_list_remove(&ext_workspace_commit.link);
	wl_list_remove(&request_activate.link);
	wl_list_remove(&request_cursor.link);
	wl_list_remove(&request_set_psel.link);
	wl_list_remove(&request_set_sel.link);
	wl_list_remove(&request_set_cursor_shape.link);
	wl_list_remove(&request_start_drag.link);
	wl_list_remove(&start_drag.link);
	wl_list_remove(&new_session_lock.link);
	if (ext_toplevel_capture_mgr)
		wl_list_remove(&new_toplevel_capture_request.link);
	if (ext_image_copy_capture_mgr)
		wl_list_remove(&image_copy_capture_new_session.link);
#ifdef XWAYLAND
	if (xwayland) {
		wl_list_remove(&new_xwayland_surface.link);
		wl_list_remove(&xwayland_ready.link);
	}
#endif
}

void
closemon(Monitor *m)
{
	/* update selmon if needed and
	 * move closed monitor's clients to the focused one */
	Client *c;
	int i = 0, nmons = wl_list_length(&mons);
	if (!nmons) {
		selmon = NULL;
	} else if (m == selmon) {
		do /* don't switch to disabled mons */
			selmon = wl_container_of(mons.next, selmon, link);
		while (!selmon->wlr_output->enabled && i++ < nmons);

		if (!selmon->wlr_output->enabled)
			selmon = NULL;
	}

	wl_list_for_each(c, &clients, link) {
		if (c->isfloating && c->geom.x > m->m.width)
			resize(c, (struct wlr_box){.x = c->geom.x - m->w.width, .y = c->geom.y,
					.width = c->geom.width, .height = c->geom.height}, 0);
		if (c->mon == m)
			setmon(c, selmon, c->tags);
	}
	focusclient(focustop(selmon), 1);
	drawbars();
}

void
commitlayersurfacenotify(struct wl_listener *listener, void *data)
{
	LayerSurface *l = wl_container_of(listener, l, surface_commit);
	struct wlr_layer_surface_v1 *layer_surface = l->layer_surface;
	struct wlr_scene_tree *scene_layer = layers[layermap[layer_surface->current.layer]];
	struct wlr_layer_surface_v1_state old_state;

	if (l->layer_surface->initial_commit) {
		client_set_scale(layer_surface->surface, l->mon->wlr_output->scale);

		/* Temporarily set the layer's current state to pending
		 * so that we can easily arrange it */
		old_state = l->layer_surface->current;
		l->layer_surface->current = l->layer_surface->pending;
		arrangelayers(l->mon);
		l->layer_surface->current = old_state;
		return;
	}

	if (l == exclusive_focus
			&& layer_surface->current.keyboard_interactive !=
				ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE)
		exclusive_focus = NULL;

	/* A mapped layer that stops asking for the keyboard (a panel kept mapped
	 * and hidden by switching to none, like helium-d77's launcher and session
	 * menu) gives it back to the focused client, as unmapping does; otherwise
	 * keys would keep going to the hidden panel. */
	if (layer_surface->current.keyboard_interactive ==
				ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE
			&& layer_surface->surface == seat->keyboard_state.focused_surface)
		focusclient(focustop(selmon), 1);

	if (layer_surface->current.committed == 0 && l->mapped == layer_surface->surface->mapped)
		return;
	l->mapped = layer_surface->surface->mapped;

	if (scene_layer != l->scene->node.parent) {
		wlr_scene_node_reparent(&l->scene->node, scene_layer);
		wl_list_remove(&l->link);
		wl_list_insert(&l->mon->layers[layer_surface->current.layer], &l->link);
		wlr_scene_node_reparent(&l->popups->node, (layer_surface->current.layer
				< ZWLR_LAYER_SHELL_V1_LAYER_TOP ? layers[LyrTop] : scene_layer));
	}

	arrangelayers(l->mon);
}

void
commitlocksurface(struct wl_listener *listener, void *data)
{
	Monitor *m = wl_container_of(listener, m, commit_lock_surface);

	if (!m->lock_surface->surface->mapped)
		return;

	wl_list_remove(&m->commit_lock_surface.link);
	wl_list_init(&m->commit_lock_surface.link);

	motionnotify(0, NULL, 0, 0, 0, 0);
}

void
commitnotify(struct wl_listener *listener, void *data)
{
	Client *c = wl_container_of(listener, c, commit);

	if (c->surface.xdg->initial_commit) {
		/*
		 * Get the monitor this client will be rendered on
		 * Note that if the user set a rule in which the client is placed on
		 * a different monitor based on its title, this will likely select
		 * a wrong monitor.
		 */
		applyrules(c);
		if (c->mon) {
			client_set_scale(client_surface(c), c->mon->wlr_output->scale);
		}
		setmon(c, NULL, 0); /* Make sure to reapply rules in mapnotify() */

		wlr_xdg_toplevel_set_wm_capabilities(c->surface.xdg->toplevel,
				WLR_XDG_TOPLEVEL_WM_CAPABILITIES_FULLSCREEN);
		if (c->decoration)
			requestdecorationmode(&c->set_decoration_mode, c->decoration);
		wlr_xdg_toplevel_set_size(c->surface.xdg->toplevel, 0, 0);
		if (!c->isfloating)
			client_set_tiled(c, WLR_EDGE_TOP | WLR_EDGE_BOTTOM | WLR_EDGE_LEFT |
					WLR_EDGE_RIGHT);
		return;
	}

	resize(c, c->geom, (c->isfloating && !c->isfullscreen));

	/* mark a pending resize as completed */
	if (c->resize && c->resize <= c->surface.xdg->current.configure_serial)
		c->resize = 0;
}

void
commitpopup(struct wl_listener *listener, void *data)
{
	struct wlr_surface *surface = data;
	struct wlr_xdg_popup *popup = wlr_xdg_popup_try_from_wlr_surface(surface);
	LayerSurface *l = NULL;
	Client *c = NULL;
	struct wlr_box box;
	int type = -1;

	if (!popup->base->initial_commit)
		return;

	type = toplevel_from_wlr_surface(popup->base->surface, &c, &l);
	if (!popup->parent || type < 0)
		return;
	popup->base->surface->data = wlr_scene_xdg_surface_create(
			popup->parent->data, popup->base);
	if ((l && !l->mon) || (c && !c->mon)) {
		wlr_xdg_popup_destroy(popup);
		return;
	}
	box = type == LayerShell ? l->mon->m : c->mon->w;
	box.x -= (type == LayerShell ? l->scene->node.x : c->geom.x - c->surface.xdg->geometry.x);
	box.y -= (type == LayerShell ? l->scene->node.y : c->geom.y - c->surface.xdg->geometry.y);
	wlr_xdg_popup_unconstrain_from_box(popup, &box);
	wl_list_remove(&listener->link);
	free(listener);
}

void
createdecoration(struct wl_listener *listener, void *data)
{
	struct wlr_xdg_toplevel_decoration_v1 *deco = data;
	Client *c = deco->toplevel->base->data;
	c->decoration = deco;

	LISTEN(&deco->events.request_mode, &c->set_decoration_mode, requestdecorationmode);
	LISTEN(&deco->events.destroy, &c->destroy_decoration, destroydecoration);

	requestdecorationmode(&c->set_decoration_mode, deco);
}

void
createidleinhibitor(struct wl_listener *listener, void *data)
{
	struct wlr_idle_inhibitor_v1 *idle_inhibitor = data;
	LISTEN_STATIC(&idle_inhibitor->events.destroy, destroyidleinhibitor);

	checkidleinhibitor(NULL);
}

void
createkeyboard(struct wlr_keyboard *keyboard)
{
	/* Set the keymap to match the group keymap */
	wlr_keyboard_set_keymap(keyboard, kb_group->wlr_group->keyboard.keymap);

	/* Add the new keyboard to the group */
	wlr_keyboard_group_add_keyboard(kb_group->wlr_group, keyboard);
}

KeyboardGroup *
createkeyboardgroup(void)
{
	KeyboardGroup *group = ecalloc(1, sizeof(*group));
	struct xkb_context *context;
	struct xkb_keymap *keymap;

	group->wlr_group = wlr_keyboard_group_create();
	group->wlr_group->data = group;

	/* Prepare an XKB keymap and assign it to the keyboard group. */
	context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
	if (!(keymap = xkb_keymap_new_from_names(context, &xkb_rules,
				XKB_KEYMAP_COMPILE_NO_FLAGS)))
		die("failed to compile keymap");

	wlr_keyboard_set_keymap(&group->wlr_group->keyboard, keymap);
	xkb_keymap_unref(keymap);
	xkb_context_unref(context);

	wlr_keyboard_set_repeat_info(&group->wlr_group->keyboard, repeat_rate, repeat_delay);

	/* Set up listeners for keyboard events */
	LISTEN(&group->wlr_group->keyboard.events.key, &group->key, keypress);
	LISTEN(&group->wlr_group->keyboard.events.modifiers, &group->modifiers, keypressmod);

	group->key_repeat_source = wl_event_loop_add_timer(event_loop, keyrepeat, group);

	/* A seat can only have one keyboard, but this is a limitation of the
	 * Wayland protocol - not wlroots. We assign all connected keyboards to the
	 * same wlr_keyboard_group, which provides a single wlr_keyboard interface for
	 * all of them. Set this combined wlr_keyboard as the seat keyboard.
	 */
	wlr_seat_set_keyboard(seat, &group->wlr_group->keyboard);
	return group;
}

void
createlayersurface(struct wl_listener *listener, void *data)
{
	struct wlr_layer_surface_v1 *layer_surface = data;
	LayerSurface *l;
	struct wlr_surface *surface = layer_surface->surface;
	struct wlr_scene_tree *scene_layer = layers[layermap[layer_surface->pending.layer]];

	if (!layer_surface->output
			&& !(layer_surface->output = selmon ? selmon->wlr_output : NULL)) {
		wlr_layer_surface_v1_destroy(layer_surface);
		return;
	}

	l = layer_surface->data = ecalloc(1, sizeof(*l));
	l->type = LayerShell;
	LISTEN(&surface->events.commit, &l->surface_commit, commitlayersurfacenotify);
	LISTEN(&surface->events.unmap, &l->unmap, unmaplayersurfacenotify);
	LISTEN(&layer_surface->events.destroy, &l->destroy, destroylayersurfacenotify);

	l->layer_surface = layer_surface;
	l->mon = layer_surface->output->data;
	l->scene_layer = wlr_scene_layer_surface_v1_create(scene_layer, layer_surface);
	l->scene = l->scene_layer->tree;
	l->popups = surface->data = wlr_scene_tree_create(layer_surface->current.layer
			< ZWLR_LAYER_SHELL_V1_LAYER_TOP ? layers[LyrTop] : scene_layer);
	l->scene->node.data = l->popups->node.data = l;

	wl_list_insert(&l->mon->layers[layer_surface->pending.layer],&l->link);
	wlr_surface_send_enter(surface, layer_surface->output);
}

void
createlocksurface(struct wl_listener *listener, void *data)
{
	SessionLock *lock = wl_container_of(listener, lock, new_surface);
	struct wlr_session_lock_surface_v1 *lock_surface = data;
	Monitor *m = lock_surface->output->data;
	struct wlr_scene_tree *scene_tree = lock_surface->surface->data
			= wlr_scene_subsurface_tree_create(lock->scene, lock_surface->surface);
	m->lock_surface = lock_surface;

	wlr_scene_node_set_position(&scene_tree->node, m->m.x, m->m.y);
	wlr_session_lock_surface_v1_configure(lock_surface, m->m.width, m->m.height);

	LISTEN(&lock_surface->events.destroy, &m->destroy_lock_surface, destroylocksurface);
	LISTEN(&lock_surface->surface->events.commit, &m->commit_lock_surface, commitlocksurface);

	if (m == selmon)
		client_notify_enter(lock_surface->surface, wlr_seat_get_keyboard(seat));
}

void
createmon(struct wl_listener *listener, void *data)
{
	/* This event is raised by the backend when a new output (aka a display or
	 * monitor) becomes available. */
	struct wlr_output *wlr_output = data;
	size_t i, ri;
	struct wlr_output_state state;
	Monitor *m;

	if (!wlr_output_init_render(wlr_output, alloc, drw))
		return;

	m = wlr_output->data = ecalloc(1, sizeof(*m));
	m->wlr_output = wlr_output;

	for (i = 0; i < LENGTH(m->layers); i++)
		wl_list_init(&m->layers[i]);

	wlr_output_state_init(&state);
	/* Initialize monitor state using configured rules */
	m->tagset[0] = m->tagset[1] = 1;
	for (ri = 0; ri < nmonrules; ri++) {
		const MonitorRule *r = &monrules[ri];
		if (!r->name || strstr(wlr_output->name, r->name)) {
			m->m.x = r->x;
			m->m.y = r->y;
			m->mfact = r->mfact;
			m->nmaster = r->nmaster;
			m->lt[0] = r->lt;
			m->lt[1] = &layouts[LENGTH(layouts) > 1 && r->lt != &layouts[1]];
			strncpy(m->ltsymbol, m->lt[m->sellt]->symbol, sizeof(m->ltsymbol));
			wlr_output_state_set_scale(&state, r->scale);
			wlr_output_state_set_transform(&state, (enum wl_output_transform)r->rr);
			break;
		}
	}

	/* Set up event listeners */
	LISTEN(&wlr_output->events.frame, &m->frame, rendermon);
	LISTEN(&wlr_output->events.destroy, &m->destroy, cleanupmon);
	LISTEN(&wlr_output->events.request_state, &m->request_state, requestmonstate);

	/* Some monitors disconnect when they are turned off and reconnect shortly
	 * after, so keep outputs that were turned off disabled.
	 * The mode is a tuple of (width, height, refresh rate), and each
	 * monitor supports only a specific set of modes. We just pick the
	 * monitor's preferred mode; a more sophisticated compositor would let
	 * the user configure it. */
	if (!monoff(wlr_output)) {
		wlr_output_state_set_mode(&state, wlr_output_preferred_mode(wlr_output));
		wlr_output_state_set_enabled(&state, 1);
	}
	wlr_output_commit_state(wlr_output, &state);
	wlr_output_state_finish(&state);

	if (!(m->drw = drwl_create()))
		die("failed to create drwl context");

	m->scene_buffer = wlr_scene_buffer_create(layers[LyrBottom], NULL);
	m->scene_buffer->point_accepts_input = baracceptsinput;
	updatebar(m);

	/* wasp: ext-workspace-v1 -- one group for this monitor, one workspace
	 * handle per tag inside it. Each handle's own `data` is an
	 * ExtWorkspaceTag (mon, tag) so extworkspacecommit() can recover
	 * both ends of an ACTIVATE/DEACTIVATE request; freed alongside the
	 * handle in cleanupmon(). Initial active/urgent state comes for free
	 * from the drawbars() call right below, which now also calls
	 * updateextworkspaces() for every monitor. */
	if (ext_workspace_mgr) {
		m->ext_group = wlr_ext_workspace_group_handle_v1_create(ext_workspace_mgr, 0);
		wlr_ext_workspace_group_handle_v1_output_enter(m->ext_group, wlr_output);
		m->ext_workspaces = ecalloc(LENGTH(tags), sizeof(*m->ext_workspaces));
		for (i = 0; i < LENGTH(tags); i++) {
			ExtWorkspaceTag *wt = ecalloc(1, sizeof(*wt));
			char id[64];
			uint32_t coord = (uint32_t)i;

			wt->mon = m;
			wt->tag = (unsigned int)i;
			snprintf(id, sizeof(id), "%s-%zu", wlr_output->name, i + 1);

			m->ext_workspaces[i] = wlr_ext_workspace_handle_v1_create(ext_workspace_mgr, id,
					EXT_WORKSPACE_HANDLE_V1_WORKSPACE_CAPABILITIES_ACTIVATE |
					EXT_WORKSPACE_HANDLE_V1_WORKSPACE_CAPABILITIES_DEACTIVATE);
			m->ext_workspaces[i]->data = wt;
			wlr_ext_workspace_handle_v1_set_group(m->ext_workspaces[i], m->ext_group);
			wlr_ext_workspace_handle_v1_set_name(m->ext_workspaces[i], tags[i]);
			/* wasp: a single-element (0-based tag index) coordinate, purely
			 * so clients that sort workspaces by `coordinates` rather than
			 * assuming a meaningful arrival order (a real one -- see
			 * Utumno's modules/Workspaces.qml) have something non-empty to
			 * sort by. Without this every workspace's coordinates array is
			 * empty, which makes such a sort a no-op (nothing to compare)
			 * and leaves the client showing whatever order it happened to
			 * receive/store them in internally, not tag order. */
			wlr_ext_workspace_handle_v1_set_coordinates(m->ext_workspaces[i], &coord, 1);
		}
	}

	wl_list_insert(&mons, &m->link);
	drawbars();

	/* The xdg-protocol specifies:
	 *
	 * If the fullscreened surface is not opaque, the compositor must make
	 * sure that other screen content not part of the same surface tree (made
	 * up of subsurfaces, popups or similarly coupled surfaces) are not
	 * visible below the fullscreened surface.
	 *
	 */
	/* updatemons() will resize and set correct position */
	m->fullscreen_bg = wlr_scene_rect_create(layers[LyrFS], 0, 0, fullscreen_bg);
	wlr_scene_node_set_enabled(&m->fullscreen_bg->node, 0);

	/* wasp: background/wallpaper blur (wasp.blur.enable, NOTES.md item
	 * 7) -- a root-level sibling of layers[], not a child of any one of
	 * them (optimized_blur blurs whatever's behind/below its own node
	 * in the scene, it isn't itself layer content). place_above(LyrBg)
	 * so it sits right over the wallpaper/root background but under
	 * every real window layer (LyrBottom and up) -- those get blurred
	 * *if* they're translucent and have their own per-window
	 * Client.blur, a separate mechanism, not this one.
	 * updatemons() sizes/positions it, same as fullscreen_bg above. */
	if (blur_enable) {
		m->blur = wlr_scene_optimized_blur_create(&scene->tree, 0, 0);
		wlr_scene_node_place_above(&m->blur->node, &layers[LyrBg]->node);
	}

	/* Adds this to the output layout in the order it was configured.
	 *
	 * The output layout utility automatically adds a wl_output global to the
	 * display, which Wayland clients can see to find out information about the
	 * output (such as DPI, scale factor, manufacturer, etc).
	 */
	m->scene_output = wlr_scene_output_create(scene, wlr_output);

	if (!wlr_output->enabled) {
		updatemons(NULL, NULL);
		return;
	}

	if (m->m.x == -1 && m->m.y == -1)
		wlr_output_layout_add_auto(output_layout, wlr_output);
	else
		wlr_output_layout_add(output_layout, wlr_output, m->m.x, m->m.y);
}

void
createnotify(struct wl_listener *listener, void *data)
{
	/* This event is raised when a client creates a new toplevel (application window). */
	struct wlr_xdg_toplevel *toplevel = data;
	Client *c = NULL;

	/* Allocate a Client for this surface */
	c = toplevel->base->data = ecalloc(1, sizeof(*c));
	c->surface.xdg = toplevel->base;
	c->bw = borderpx;

	LISTEN(&toplevel->base->surface->events.commit, &c->commit, commitnotify);
	LISTEN(&toplevel->base->surface->events.map, &c->map, mapnotify);
	LISTEN(&toplevel->base->surface->events.unmap, &c->unmap, unmapnotify);
	LISTEN(&toplevel->events.destroy, &c->destroy, destroynotify);
	LISTEN(&toplevel->events.request_fullscreen, &c->fullscreen, fullscreennotify);
	LISTEN(&toplevel->events.request_maximize, &c->maximize, maximizenotify);
	LISTEN(&toplevel->events.set_title, &c->set_title, updatetitle);
}

void
createpointer(struct wlr_pointer *pointer)
{
	struct libinput_device *device;
	if (wlr_input_device_is_libinput(&pointer->base)
			&& (device = wlr_libinput_get_device_handle(&pointer->base))) {

		if (libinput_device_config_tap_get_finger_count(device)) {
			libinput_device_config_tap_set_enabled(device, tap_to_click);
			libinput_device_config_tap_set_drag_enabled(device, tap_and_drag);
			libinput_device_config_tap_set_drag_lock_enabled(device, drag_lock);
			libinput_device_config_tap_set_button_map(device, button_map);
		}

		if (libinput_device_config_scroll_has_natural_scroll(device))
			libinput_device_config_scroll_set_natural_scroll_enabled(device, natural_scrolling);

		if (libinput_device_config_dwt_is_available(device))
			libinput_device_config_dwt_set_enabled(device, disable_while_typing);

		if (libinput_device_config_left_handed_is_available(device))
			libinput_device_config_left_handed_set(device, left_handed);

		if (libinput_device_config_middle_emulation_is_available(device))
			libinput_device_config_middle_emulation_set_enabled(device, middle_button_emulation);

		if (libinput_device_config_scroll_get_methods(device) != LIBINPUT_CONFIG_SCROLL_NO_SCROLL)
			libinput_device_config_scroll_set_method(device, scroll_method);

		if (libinput_device_config_click_get_methods(device) != LIBINPUT_CONFIG_CLICK_METHOD_NONE)
			libinput_device_config_click_set_method(device, click_method);

		if (libinput_device_config_send_events_get_modes(device))
			libinput_device_config_send_events_set_mode(device, send_events_mode);

		if (libinput_device_config_accel_is_available(device)) {
			libinput_device_config_accel_set_profile(device, accel_profile);
			libinput_device_config_accel_set_speed(device, accel_speed);
		}
	}

	wlr_cursor_attach_input_device(cursor, &pointer->base);
}

void
createpointerconstraint(struct wl_listener *listener, void *data)
{
	PointerConstraint *pointer_constraint = ecalloc(1, sizeof(*pointer_constraint));
	pointer_constraint->constraint = data;
	LISTEN(&pointer_constraint->constraint->events.destroy,
			&pointer_constraint->destroy, destroypointerconstraint);
}

void
createpopup(struct wl_listener *listener, void *data)
{
	/* This event is raised when a client (either xdg-shell or layer-shell)
	 * creates a new popup. */
	struct wlr_xdg_popup *popup = data;
	LISTEN_STATIC(&popup->base->surface->events.commit, commitpopup);
}

void
cursorconstrain(struct wlr_pointer_constraint_v1 *constraint)
{
	if (active_constraint == constraint)
		return;

	if (active_constraint)
		wlr_pointer_constraint_v1_send_deactivated(active_constraint);

	active_constraint = constraint;
	wlr_pointer_constraint_v1_send_activated(constraint);
}

void
cursorframe(struct wl_listener *listener, void *data)
{
	/* This event is forwarded by the cursor when a pointer emits a frame
	 * event. Frame events are sent after regular pointer events to group
	 * multiple events together. For instance, two axis events may happen at the
	 * same time, in which case a frame event won't be sent in between. */
	/* Notify the client with pointer focus of the frame event. */
	wlr_seat_pointer_notify_frame(seat);
}

void
cursorwarptohint(void)
{
	Client *c = NULL;
	double sx = active_constraint->current.cursor_hint.x;
	double sy = active_constraint->current.cursor_hint.y;

	toplevel_from_wlr_surface(active_constraint->surface, &c, NULL);
	if (c && active_constraint->current.cursor_hint.enabled) {
		wlr_cursor_warp(cursor, NULL, sx + c->geom.x + c->bw, sy + c->geom.y + c->bw);
		wlr_seat_pointer_warp(active_constraint->seat, sx, sy);
	}
}

void
destroydecoration(struct wl_listener *listener, void *data)
{
	Client *c = wl_container_of(listener, c, destroy_decoration);
	c->decoration = NULL;

	wl_list_remove(&c->destroy_decoration.link);
	wl_list_remove(&c->set_decoration_mode.link);
}

void
destroydragicon(struct wl_listener *listener, void *data)
{
	/* Focus enter isn't sent during drag, so refocus the focused node. */
	focusclient(focustop(selmon), 1);
	motionnotify(0, NULL, 0, 0, 0, 0);
	wl_list_remove(&listener->link);
	free(listener);
}

void
destroyidleinhibitor(struct wl_listener *listener, void *data)
{
	/* `data` is the wlr_surface of the idle inhibitor being destroyed,
	 * at this point the idle inhibitor is still in the list of the manager */
	checkidleinhibitor(wlr_surface_get_root_surface(data));
	wl_list_remove(&listener->link);
	free(listener);
}

void
destroylayersurfacenotify(struct wl_listener *listener, void *data)
{
	LayerSurface *l = wl_container_of(listener, l, destroy);

	wl_list_remove(&l->link);
	wl_list_remove(&l->destroy.link);
	wl_list_remove(&l->unmap.link);
	wl_list_remove(&l->surface_commit.link);
	wlr_scene_node_destroy(&l->scene->node);
	wlr_scene_node_destroy(&l->popups->node);
	free(l);
}

void
destroylock(SessionLock *lock, int unlock)
{
	wlr_seat_keyboard_notify_clear_focus(seat);
	if ((locked = !unlock))
		goto destroy;

	wlr_scene_node_set_enabled(&locked_bg->node, 0);

	focusclient(focustop(selmon), 0);
	motionnotify(0, NULL, 0, 0, 0, 0);

destroy:
	wl_list_remove(&lock->new_surface.link);
	wl_list_remove(&lock->unlock.link);
	wl_list_remove(&lock->destroy.link);

	wlr_scene_node_destroy(&lock->scene->node);
	cur_lock = NULL;
	free(lock);
}

void
destroylocksurface(struct wl_listener *listener, void *data)
{
	Monitor *m = wl_container_of(listener, m, destroy_lock_surface);
	struct wlr_session_lock_surface_v1 *surface, *lock_surface = m->lock_surface;

	m->lock_surface = NULL;
	wl_list_remove(&m->destroy_lock_surface.link);
	wl_list_remove(&m->commit_lock_surface.link);

	if (lock_surface->surface != seat->keyboard_state.focused_surface)
		return;

	if (locked && cur_lock && !wl_list_empty(&cur_lock->surfaces)) {
		surface = wl_container_of(cur_lock->surfaces.next, surface, link);
		client_notify_enter(surface->surface, wlr_seat_get_keyboard(seat));
	} else if (!locked) {
		focusclient(focustop(selmon), 1);
	} else {
		wlr_seat_keyboard_clear_focus(seat);
	}
}

void
destroynotify(struct wl_listener *listener, void *data)
{
	/* Called when the xdg_toplevel is destroyed. */
	Client *c = wl_container_of(listener, c, destroy);
	wl_list_remove(&c->destroy.link);
	wl_list_remove(&c->set_title.link);
	wl_list_remove(&c->fullscreen.link);
#ifdef XWAYLAND
	if (c->type != XDGShell) {
		wl_list_remove(&c->activate.link);
		wl_list_remove(&c->associate.link);
		wl_list_remove(&c->configure.link);
		wl_list_remove(&c->dissociate.link);
		wl_list_remove(&c->set_geometry.link);
		wl_list_remove(&c->set_hints.link);
	} else
#endif
	{
		wl_list_remove(&c->commit.link);
		wl_list_remove(&c->map.link);
		wl_list_remove(&c->unmap.link);
		wl_list_remove(&c->maximize.link);
		if (c->decoration) {
			wl_list_remove(&c->set_decoration_mode.link);
			wl_list_remove(&c->destroy_decoration.link);
		}
	}
	free(c);
}

void
destroypointerconstraint(struct wl_listener *listener, void *data)
{
	PointerConstraint *pointer_constraint = wl_container_of(listener, pointer_constraint, destroy);

	if (active_constraint == pointer_constraint->constraint) {
		cursorwarptohint();
		active_constraint = NULL;
	}

	wl_list_remove(&pointer_constraint->destroy.link);
	free(pointer_constraint);
}

void
destroysessionlock(struct wl_listener *listener, void *data)
{
	SessionLock *lock = wl_container_of(listener, lock, destroy);
	destroylock(lock, 0);
}

void
destroykeyboardgroup(struct wl_listener *listener, void *data)
{
	KeyboardGroup *group = wl_container_of(listener, group, destroy);
	wl_event_source_remove(group->key_repeat_source);
	wl_list_remove(&group->key.link);
	wl_list_remove(&group->modifiers.link);
	wl_list_remove(&group->destroy.link);
	wlr_keyboard_group_destroy(group->wlr_group);
	free(group);
}

Monitor *
dirtomon(enum wlr_direction dir)
{
	struct wlr_output *next;
	if (!wlr_output_layout_get(output_layout, selmon->wlr_output))
		return selmon;
	if ((next = wlr_output_layout_adjacent_output(output_layout,
			dir, selmon->wlr_output, selmon->m.x, selmon->m.y)))
		return next->data;
	if ((next = wlr_output_layout_farthest_output(output_layout,
			dir ^ (WLR_DIRECTION_LEFT | WLR_DIRECTION_RIGHT |
					WLR_DIRECTION_UP | WLR_DIRECTION_DOWN),
			selmon->wlr_output, selmon->m.x, selmon->m.y)))
		return next->data;
	return selmon;
}

void
drawbar(Monitor *m)
{
	int x = 0, w, tw = 0, moveright = 0;
	int boxs = m->drw->font->height / 9;
	int boxw = m->drw->font->height / 6 + 2;
	uint32_t i, j, occ = 0, urg = 0;
	Client *c;
	Buffer *buf;

	if (!m->scene_buffer->node.enabled)
		return;
	if (!(buf = bufmon(m)))
		return;

	if (barlayout[0] == '\0')
		barlayout = "tln|s";

	/* wasp: m->b.width is the buffer's own (physical-pixel) width -- not
	 * m->w.width, which is the monitor's usable area in layout/logical
	 * coordinates and only equals m->b.width when scale == 1. Using
	 * m->w.width here left a blank strip along the buffer's own right edge
	 * (of size m->b.width - m->w.width) at any other scale, since the
	 * bar's pixel buffer itself is always allocated at m->b.width. */
	drwl_text(m->drw, 0, 0, m->b.width, m->b.height, 0, "", 0); /* draw background */

	for (i = 0; i < strlen(barlayout); i++) {
		switch (barlayout[i]) {
			case 'l':
				w = TEXTW(m, m->ltsymbol);
				drwl_setscheme(m->drw, colors[SchemeNorm]);
				if (moveright) {
					x -= w;
					drwl_text(m->drw, x, 0, w, m->b.height, m->lrpad / 2, m->ltsymbol, 0);
				} else
					x = drwl_text(m->drw, x, 0, w, m->b.height, m->lrpad / 2, m->ltsymbol, 0);
				break;

			case 'n':
        c = focustop(m);
        
        if (c) {
          tw = TEXTW(m, client_get_title(c));
          if (moveright)
            x -= tw;

          drwl_setscheme(m->drw, colors[m == selmon ? SchemeSel : SchemeNorm]);
          drwl_text(m->drw, x, 0, moveright ? tw : m->b.width, m->b.height, m->lrpad / 2, client_get_title(c), 0);

          if (c && c->isfloating)
            drwl_rect(m->drw, x + boxs, boxs, boxw, boxw, 0, 0);

        } else {
          drwl_setscheme(m->drw, colors[SchemeNorm]);
          drwl_rect(m->drw, x, 0, tw, m->b.height, 1, 1);
        }

        if (!moveright)
          x += tw;
				break;

			case 's':
				if (m == selmon) { /* status is only drawn on selected monitor */
					drwl_setscheme(m->drw, colors[SchemeNorm]);
					tw = TEXTW(m, stext) - m->lrpad + 2; /* 2px right padding */
					if (moveright) {
						x -= tw;
						drwl_text(m->drw, x, 0, tw, m->b.height, 0, stext, 0);
					} else
						x = drwl_text(m->drw, x, 0, tw, m->b.height, 0, stext, 0);
				}
				break;

			case 't':
        wl_list_for_each(c, &clients, link)  {
          if (c->mon != m)
            continue;
					occ |= c->tags;
					if (c->isurgent)
						urg |= c->tags;
				}

       c = focustop(m); 

				/* tags */
				if (moveright) {
					tw = 0;
					for (j = 0; j < LENGTH(tags); j++) {
						tw += TEXTW(m, tags[j]);
					}
					x -= tw;
				}
				for (j = 0; j < LENGTH(tags); j++) {
					w = TEXTW(m, tags[j]);
					drwl_setscheme(m->drw, colors[m->tagset[m->seltags] & 1 << j ? SchemeSel : SchemeNorm]);
					drwl_text(m->drw, x, 0, w, m->b.height, m->lrpad / 2, tags[j], urg & 1 << j);
					if (occ & 1 << j)
						drwl_rect(m->drw, x + boxs, boxs, boxw, boxw,
							m == selmon && c && c->tags & 1 << j,
							urg & 1 << i);
					x += w;
				}
				if (moveright)
					x -= tw;
				break;

			case '|':
				moveright = 1;
				x = m->b.width;
				break;
    }
  }

  
	wlr_scene_buffer_set_dest_size(m->scene_buffer,
		m->b.real_width, m->b.real_height);
	wlr_scene_node_set_position(&m->scene_buffer->node, m->m.x,
		m->m.y + (topbar ? 0 : m->m.height - m->b.real_height));
	wlr_scene_buffer_set_buffer(m->scene_buffer, &buf->base);
	wlr_buffer_unlock(&buf->base);
}

void
drawbars(void)
{
	Monitor *m = NULL;

	wl_list_for_each(m, &mons, link) {
		updateextworkspaces(m);
		drawbar(m);
	}
	publishworkspaces();
}

/* wasp: ext-workspace-v1 has no "occupied" state, so the d77 compositors
 * (wasp, whiplash, spitfire) publish window counts for the d77 shells
 * (Utumno, quickshell-d77, fabric-d77, helium-d77) the same way: the file
 * from workspacesfilepath(), one line per workspace, "<ext-workspace id>
 * <window count>". Ids are the ones createmon() gives the ext-workspace
 * handles ("<output>-<tag>"). Clients on several tags count on each; the
 * scratchpad tag (SPTAG) is not a workspace and is left out. drawbars()
 * runs often, so the file is only rewritten when it changes, beside the
 * real one and renamed into place so readers never see half of it. */
static void
workspacesfilepath(char *path, size_t size)
{
	const char *dir = getenv("XDG_RUNTIME_DIR");
	const char *display = getenv("WAYLAND_DISPLAY");

	path[0] = '\0';
	if (dir && *dir && display && *display)
		snprintf(path, size, "%s/d77-workspaces-%s", dir, display);
}

void
publishworkspaces(void)
{
	static char last[4096];
	char body[4096], path[PATH_MAX], tmp[PATH_MAX + 8];
	size_t len = 0;
	unsigned int i, count;
	Monitor *m;
	Client *c;
	FILE *f;

	if (!ext_workspace_mgr || workspaces_unpublished)
		return;
	workspacesfilepath(path, sizeof(path));
	if (!path[0])
		return;

	body[0] = '\0';
	wl_list_for_each(m, &mons, link) {
		if (!m->ext_workspaces)
			continue;
		for (i = 0; i < LENGTH(tags); i++) {
			count = 0;
			wl_list_for_each(c, &clients, link)
				if (c->mon == m && (c->tags & (1u << i)))
					count++;
			len += (size_t)snprintf(body + len, sizeof(body) - len, "%s-%u %u\n",
					m->wlr_output->name, i + 1, count);
			if (len >= sizeof(body))
				return; /* more outputs than any real setup */
		}
	}
	if (strcmp(body, last) == 0)
		return;

	snprintf(tmp, sizeof(tmp), "%s.new", path);
	if (!(f = fopen(tmp, "w")))
		return;
	fputs(body, f);
	if (fclose(f) == 0 && rename(tmp, path) == 0)
		memcpy(last, body, len + 1);
}

/* wasp: keeps ext-workspace-v1 state in sync with this monitor's tags --
 * active mirrors m->tagset[m->seltags], urgent mirrors whether any client
 * currently on that tag (and this monitor) has isurgent set. Called from
 * drawbars() above, which already runs at every "something about tags/
 * clients changed" point in this file -- independent of whether the
 * built-in bar itself is enabled, unlike drawbar()'s own occ/urg
 * computation (skipped outright when the bar's scene buffer is
 * disabled). */
void
updateextworkspaces(Monitor *m)
{
	Client *c;
	uint32_t j, urg = 0;

	if (!m->ext_workspaces)
		return;

	wl_list_for_each(c, &clients, link) {
		if (c->mon == m && c->isurgent)
			urg |= c->tags;
	}

	for (j = 0; j < LENGTH(tags); j++) {
		wlr_ext_workspace_handle_v1_set_active(m->ext_workspaces[j],
				(m->tagset[m->seltags] & (1u << j)) != 0);
		wlr_ext_workspace_handle_v1_set_urgent(m->ext_workspaces[j],
				(urg & (1u << j)) != 0);
	}
}

/* wasp: handles ACTIVATE/DEACTIVATE requests from ext-workspace-v1 clients
 * (a bar's workspace pill clicked, etc.) -- reuses view()/toggleview()
 * verbatim rather than duplicating their logic, via the exact same
 * "selmon = <target monitor>, then call the ordinary selmon-relative
 * action" pattern buttonpress() already uses for clicks landing on a
 * monitor that isn't the currently focused one (see its own
 * `selmon = xytomon(...)` before dispatching a Button's action). wasp's 9
 * tags are fixed (see createmon()) so CREATE_WORKSPACE/ASSIGN/REMOVE are
 * never offered as capabilities and are ignored here if a client sends
 * one anyway. */
void
extworkspacecommit(struct wl_listener *listener, void *data)
{
	struct wlr_ext_workspace_v1_commit_event *event = data;
	struct wlr_ext_workspace_v1_request *req;
	struct wlr_ext_workspace_handle_v1 *ws;
	ExtWorkspaceTag *wt;

	wl_list_for_each(req, event->requests, link) {
		switch (req->type) {
		case WLR_EXT_WORKSPACE_V1_REQUEST_ACTIVATE:
			if (!(ws = req->activate.workspace) || !(wt = ws->data))
				break;
			selmon = wt->mon;
			view(&(Arg){ .ui = 1u << wt->tag });
			break;
		case WLR_EXT_WORKSPACE_V1_REQUEST_DEACTIVATE:
			if (!(ws = req->deactivate.workspace) || !(wt = ws->data))
				break;
			selmon = wt->mon;
			toggleview(&(Arg){ .ui = 1u << wt->tag });
			break;
		default:
			break;
		}
	}
}

void
focusclient(Client *c, int lift)
{
	struct wlr_surface *old = seat->keyboard_state.focused_surface;
	int unused_lx, unused_ly, old_client_type;
	Client *old_c = NULL;
	LayerSurface *old_l = NULL;

	if (locked)
		return;

	overview_damage(c ? c->mon : NULL);

	/* Raise client in stacking order if requested */
	if (c && lift)
		wlr_scene_node_raise_to_top(&c->scene->node);

	if (c && client_surface(c) == old)
		return;

	if ((old_client_type = toplevel_from_wlr_surface(old, &old_c, &old_l)) == XDGShell) {
		struct wlr_xdg_popup *popup, *tmp;
		wl_list_for_each_safe(popup, tmp, &old_c->surface.xdg->popups, link)
			wlr_xdg_popup_destroy(popup);
	}

	if (old_c && old_c == exclusive_focus && client_wants_focus(old_c))
		exclusive_focus = NULL;

	/* Put the new client atop the focus stack and select its monitor */
	if (c && !client_is_unmanaged(c)) {
		wl_list_remove(&c->flink);
		wl_list_insert(&fstack, &c->flink);
		selmon = c->mon;
		c->isurgent = 0;

		/* Don't change border color if there is an exclusive focus or we are
		 * handling a drag operation */
		if (!exclusive_focus && !seat->drag)
			client_set_border_color(c, (float[])COLOR(colors[SchemeSel][ColBorder]));
	}

	/* If an overlay is focused, don't focus or activate the client,
	 * but only update its position in fstack to render its border with its color
	 * and focus it after the overlay is closed. */
	if (old && (!c || client_surface(c) != old)
			&& old_client_type == LayerShell && wlr_scene_node_coords(
				&old_l->scene->node, &unused_lx, &unused_ly)
			&& old_l->layer_surface->current.layer >= ZWLR_LAYER_SHELL_V1_LAYER_TOP
			&& old_l->layer_surface->current.keyboard_interactive == ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE)
		return;

	/* Deactivate the last managed client, even when the focus is leaving
	 * an unmanaged surface (a menu) it spawned, so the client closes it.
	 * Focusing an unmanaged client or a layer surface keeps its border
	 * color, as in dwm and sway. */
	if (focused_client && focused_client != c && !(c && client_is_unmanaged(c))) {
		struct wlr_surface *s = client_surface(focused_client);
		if (c)
			client_set_border_color(focused_client, (float[])COLOR(colors[SchemeNorm][ColBorder]));
		if (s && s->mapped)
			client_activate_surface(s, 0);
		focused_client = NULL;
	}
	drawbars();

	if (!c) {
		/* With no client, all we have left is to clear focus */
		wlr_seat_keyboard_notify_clear_focus(seat);
		return;
	}

	/* Change cursor surface */
	motionnotify(0, NULL, 0, 0, 0, 0);

	/* Have a client, so focus its top-level wlr_surface */
	client_notify_enter(client_surface(c), wlr_seat_get_keyboard(seat));

	/* Activate the new client */
	client_activate_surface(client_surface(c), 1);

	if (!client_is_unmanaged(c))
		focused_client = c;
}

void
focusmon(const Arg *arg)
{
	int i = 0, nmons = wl_list_length(&mons);
	if (nmons) {
		do /* don't switch to disabled mons */
			selmon = dirtomon(arg->i);
		while (!selmon->wlr_output->enabled && i++ < nmons);
	}
	focusclient(focustop(selmon), 1);
}

void
focusstack(const Arg *arg)
{
	/* Focus the next or previous client (in tiling order) on selmon */
	Client *c, *sel = focustop(selmon);
	if (!sel || (sel->isfullscreen && !client_has_children(sel)))
		return;
	if (arg->i > 0) {
		wl_list_for_each(c, &sel->link, link) {
			if (&c->link == &clients)
				continue; /* wrap past the sentinel node */
			if (VISIBLEON(c, selmon))
				break; /* found it */
		}
	} else {
		wl_list_for_each_reverse(c, &sel->link, link) {
			if (&c->link == &clients)
				continue; /* wrap past the sentinel node */
			if (VISIBLEON(c, selmon))
				break; /* found it */
		}
	}
	/* If only one client is visible on selmon, then c == sel */
	focusclient(c, 1);
}

/* We probably should change the name of this: it sounds like it
 * will focus the topmost client of this mon, when actually will
 * only return that client */
Client *
focustop(Monitor *m)
{
	Client *c;

	wl_list_for_each(c, &fstack, flink)
		if (VISIBLEON(c, m) && c->isfullscreen)
			return c;

	wl_list_for_each(c, &fstack, flink)
		if (VISIBLEON(c, m))
			return c;
	return NULL;
}

void
fullscreennotify(struct wl_listener *listener, void *data)
{
	Client *c = wl_container_of(listener, c, fullscreen);
	setfullscreen(c, client_wants_fullscreen(c));
}

void
gpureset(struct wl_listener *listener, void *data)
{
	struct wlr_renderer *old_drw = drw;
	struct wlr_allocator *old_alloc = alloc;
	struct Monitor *m;
	/* wasp: fx_renderer_create(), not wlr_renderer_autocreate() -- see
	 * setup()'s own comment on this same swap. Recreating the plain
	 * wlroots renderer here instead would silently drop rounded
	 * corners/blur after any GPU-lost recovery, not just fail to apply
	 * new ones. */
	if (!(drw = fx_renderer_create(backend)))
		die("couldn't recreate renderer");

	if (!(alloc = wlr_allocator_autocreate(backend, drw)))
		die("couldn't recreate allocator");

	wl_list_remove(&gpu_reset.link);
	wl_signal_add(&drw->events.lost, &gpu_reset);

	wlr_compositor_set_renderer(compositor, drw);

	wl_list_for_each(m, &mons, link) {
		wlr_output_init_render(m->wlr_output, alloc, drw);
	}

	wlr_allocator_destroy(old_alloc);
	wlr_renderer_destroy(old_drw);
}

void
handlesig(int signo)
{
	if (signo == SIGCHLD) {
		pid_t pid;
		while ((pid = waitpid(-1, NULL, WNOHANG)) > 0) {
			/* Null out any autostart_pids[] entry that already exited on
			 * its own, so cleanup() doesn't later kill()/waitpid() a pid
			 * the kernel may since have handed to some unrelated process. */
			size_t i;
			for (i = 0; i < autostart_pids_len; i++)
				if (autostart_pids[i] == pid)
					autostart_pids[i] = -1;
		}
	} else if (signo == SIGINT || signo == SIGTERM) {
		quit(NULL);
	} else if (signo == SIGHUP && hup_pipe[1] >= 0) {
		int saved = errno;
		(void)!write(hup_pipe[1], "", 1);
		errno = saved;
	}
}

int
hupin(int fd, uint32_t mask, void *data)
{
	/* `pkill -HUP -x wasp` (what Kantele's "Save and apply" sends) does the
	 * same as the reload action. Drain first: several signals in a row
	 * still mean one reload. */
	char buf[64];
	while (read(fd, buf, sizeof(buf)) > 0)
		;
	reload(NULL);
	return 0;
}

void
incnmaster(const Arg *arg)
{
	if (!arg || !selmon)
		return;
	selmon->nmaster = MAX(selmon->nmaster + arg->i, 0);
	arrange(selmon);
}

void
inputdevice(struct wl_listener *listener, void *data)
{
	/* This event is raised by the backend when a new input device becomes
	 * available. */
	struct wlr_input_device *device = data;
	uint32_t caps;

	switch (device->type) {
	case WLR_INPUT_DEVICE_KEYBOARD:
		createkeyboard(wlr_keyboard_from_input_device(device));
		break;
	case WLR_INPUT_DEVICE_POINTER:
		createpointer(wlr_pointer_from_input_device(device));
		break;
	default:
		/* TODO handle other input device types */
		break;
	}

	/* We need to let the wlr_seat know what our capabilities are, which is
	 * communiciated to the client. In dwl we always have a cursor, even if
	 * there are no pointer devices, so we always include that capability. */
	/* TODO do we actually require a cursor? */
	caps = WL_SEAT_CAPABILITY_POINTER;
	if (!wl_list_empty(&kb_group->wlr_group->devices))
		caps |= WL_SEAT_CAPABILITY_KEYBOARD;
	wlr_seat_set_capabilities(seat, caps);
}

const Key *
keybinding(uint32_t mods, xkb_keysym_t sym)
{
	/*
	 * Here we handle compositor keybindings. This is when the compositor is
	 * processing keys, rather than passing them on to the client for its own
	 * processing.
	 */
	/* keys[]/nkeys are built at runtime by luaconfig.c now (config.lua's
	 * wasp.keys), not a compile-time array, so this can't use END()/LENGTH()
	 * anymore -- walk it by count instead. */
	size_t ki;
	const Key *k;
	if (sym == XKB_KEY_NoSymbol)
		return NULL;
	for (ki = 0; ki < nkeys; ki++) {
		k = &keys[ki];
		if (CLEANMASK(mods) == CLEANMASK(k->mod)
				&& xkb_keysym_to_lower(sym) == xkb_keysym_to_lower(k->keysym)
				&& k->func) {
			/* "none" switches off a binding further down the list (a
			 * Kantele override, say): stop looking and let the key
			 * through to the focused client. */
			return k->func == noaction ? NULL : k;
		}
	}
	return NULL;
}

void
keypress(struct wl_listener *listener, void *data)
{
	int i;
	/* This event is raised when a key is pressed or released. */
	KeyboardGroup *group = wl_container_of(listener, group, key);
	struct wlr_keyboard_key_event *event = data;

	/* Translate libinput keycode -> xkbcommon */
	uint32_t keycode = event->keycode + 8;
	struct wlr_keyboard *kb = &group->wlr_group->keyboard;
	xkb_layout_index_t layout = xkb_state_key_get_layout(kb->xkb_state, keycode);
	int handled = 0, repeat = 0;

	/* Only one keysym per level: multiple keysyms per keycode don't
	 * really exist in the real world */
	for (i = 0; i < 2; i++) {
		const xkb_keysym_t *syms;
		group->keysyms[i] = xkb_keymap_key_get_syms_by_level(kb->keymap,
				keycode, layout, (xkb_level_index_t)i, &syms) ? syms[0] : XKB_KEY_NoSymbol;
	}
	group->keysyms[2] = xkb_state_key_get_one_sym(kb->xkb_state, keycode);
	group->mods = wlr_keyboard_get_modifiers(kb);

	wlr_idle_notifier_v1_notify_activity(idle_notifier, seat);

	/* On _press_ if there is no active screen locker,
	 * attempt to process a compositor keybinding. */
	if (!locked && event->state == WL_KEYBOARD_KEY_STATE_PRESSED) {
		if (overview.mon && !(CLEANMASK(group->mods) & ~WLR_MODIFIER_MOD2)
				&& overview_key(group->keysyms[2]))
			handled = 1;
		for (i = 0; !handled && i < 3; i++) {
			const Key *key = keybinding(group->mods, group->keysyms[i]);
			if (key) {
				repeat = key->func != toggleoverview;
				key->func(&key->arg);
				handled = 1;
				break;
			}
		}
		handled = handled || overview.mon;
	}

	if (repeat && !overview.mon && group->wlr_group->keyboard.repeat_info.delay > 0)
		wl_event_source_timer_update(group->key_repeat_source,
				group->wlr_group->keyboard.repeat_info.delay);
	else
		wl_event_source_timer_update(group->key_repeat_source, 0);

	if (handled) {
		consumed[event->keycode] = 1;
		return;
	}

	if (consumed[event->keycode]) {
		if (event->state == WL_KEYBOARD_KEY_STATE_RELEASED)
			consumed[event->keycode] = 0;
		return; /* Don't pass to the client the release event of a handled key-press */
	}
	wlr_seat_set_keyboard(seat, &group->wlr_group->keyboard);
	/* Pass unhandled keycodes along to the client. */
	wlr_seat_keyboard_notify_key(seat, event->time_msec,
			event->keycode, event->state);
}

void
keypressmod(struct wl_listener *listener, void *data)
{
	/* This event is raised when a modifier key, such as shift or alt, is
	 * pressed. We simply communicate this to the client. */
	KeyboardGroup *group = wl_container_of(listener, group, modifiers);

	wlr_seat_set_keyboard(seat, &group->wlr_group->keyboard);
	/* Send modifiers to the client. */
	wlr_seat_keyboard_notify_modifiers(seat,
			&group->wlr_group->keyboard.modifiers);
}

int
keyrepeat(void *data)
{
	KeyboardGroup *group = data;
	int i;
	if (locked || overview.mon || group->wlr_group->keyboard.repeat_info.rate <= 0)
		return 0;

	wl_event_source_timer_update(group->key_repeat_source,
			1000 / group->wlr_group->keyboard.repeat_info.rate);

	for (i = 0; i < 3; i++) {
		const Key *key = keybinding(group->mods, group->keysyms[i]);
		if (key) {
			key->func(&key->arg);
			break;
		}
	}

	return 0;
}

void
killclient(const Arg *arg)
{
	Client *sel = focustop(selmon);
	if (sel)
		client_send_close(sel);
}

void
locksession(struct wl_listener *listener, void *data)
{
	struct wlr_session_lock_v1 *session_lock = data;
	SessionLock *lock;
	wlr_scene_node_set_enabled(&locked_bg->node, 1);
	if (cur_lock) {
		wlr_session_lock_v1_destroy(session_lock);
		return;
	}
	overview_dismiss();
	lock = session_lock->data = ecalloc(1, sizeof(*lock));
	focusclient(NULL, 0);

	lock->scene = wlr_scene_tree_create(layers[LyrBlock]);
	cur_lock = lock->lock = session_lock;
	locked = 1;

	/* Cancel any interactive move/resize and take the pointer focus away
	 * from the clients below the lock screen */
	cursor_mode = CurNormal;
	grabc = NULL;
	motionnotify(0, NULL, 0, 0, 0, 0);

	LISTEN(&session_lock->events.new_surface, &lock->new_surface, createlocksurface);
	LISTEN(&session_lock->events.destroy, &lock->destroy, destroysessionlock);
	LISTEN(&session_lock->events.unlock, &lock->unlock, unlocksession);

	wlr_session_lock_v1_send_locked(session_lock);
}

void
mapnotify(struct wl_listener *listener, void *data)
{
	/* Called when the surface is mapped, or ready to display on-screen. */
	Client *p = NULL;
	Client *w, *c = wl_container_of(listener, c, map);
	Monitor *m;

	/* Create scene tree for this client and its border */
	c->scene = client_surface(c)->data = wlr_scene_tree_create(layers[LyrTile]);
	/* Enabled later by a call to arrange() */
	wlr_scene_node_set_enabled(&c->scene->node, client_is_unmanaged(c));
	c->scene_surface = c->type == XDGShell
			? wlr_scene_xdg_surface_create(c->scene, c->surface.xdg)
			: wlr_scene_subsurface_tree_create(c->scene, client_surface(c));
	c->scene->node.data = c->scene_surface->node.data = c;

	client_get_geometry(c, &c->geom);

	/* wasp: one-shot flag, consumed by whichever resize() call fires
	 * first for this client below (setmon(), the scratchpad reveal a bit
	 * further down, or tile()/dwindle()/monocle()'s first pass once
	 * arrange() runs) -- see start_animation(). Harmless if never
	 * consumed (unmanaged clients never go through resize()).
	 * open_pending stays set across every one of those synchronous calls
	 * (cleared only by this tween's first real animate_client() tick, see
	 * its own comment on struct wasp_animation) so each one recomputes a
	 * fresh start box instead of carrying forward an earlier, possibly
	 * wrongly fractional-scale-negotiated one. wasp.animations, see
	 * NOTES.md item 3. */
	c->anim.pending_action = AnimOpen;
	c->anim.open_pending = 1;

	/* Handle unmanaged clients first so we can return prior create borders */
	if (client_is_unmanaged(c)) {
		/* Unmanaged clients always are floating */
		wlr_scene_node_reparent(&c->scene->node, layers[LyrUnmanaged]);
		wlr_scene_node_set_position(&c->scene->node, c->geom.x, c->geom.y);
		if (client_wants_focus(c)) {
			focusclient(c, 1);
			exclusive_focus = c;
		}
		goto unset_fullscreen;
	}

	/* wasp: single rect, not 4 strips -- see the Client struct's own
	 * comment on this, and NOTES.md item 7. Local (0, 0), lowered to
	 * bottom so content (added right after, in the caller) renders on
	 * top of it -- apply_client_geom() sizes/positions/rounds it on
	 * every real geometry write from here on, this is just the initial
	 * creation. */
	c->border = wlr_scene_rect_create(c->scene, 0, 0,
		(float[])COLOR(colors[c->isurgent ? SchemeUrg : SchemeNorm][ColBorder]));
	c->border->node.data = c;
	wlr_scene_node_lower_to_bottom(&c->border->node);

	/* wasp: per-window blur-behind (wasp.blur.enable, NOTES.md item 7) --
	 * lowered below the border (just created above), which is itself
	 * already below content -- render order bottom to top ends up
	 * blur, border, content. apply_client_geom() sizes/positions/rounds
	 * it from here on. */
	if (blur_enable) {
		c->blur = wlr_scene_blur_create(c->scene, 0, 0);
		wlr_scene_node_lower_to_bottom(&c->blur->node);
	}

	/* wasp: modern screen-capture protocol + per-window capture privacy
	 * (NOTES.md item 9). shield is a plain opaque rect, disabled until
	 * sync_shield() has a reason to show it -- not theme-colored on
	 * purpose, so it reads unambiguously as "hidden from capture", not
	 * as a themed border/background. foreign-toplevel handle + the
	 * standalone capture_scene (a tiny scene root holding just this
	 * client's own surface, decoupled from c->scene so a single-window
	 * capture request still works while this client is on a currently
	 * inactive tag, where arrange() disables c->scene->node) both get
	 * created eagerly here, same as the border rects -- the actual
	 * per-window capture *source* (capture_source) stays lazy, only
	 * created on this client's first real capture request, see
	 * handle_new_toplevel_capture_request(). */
	c->shield = wlr_scene_rect_create(c->scene, 0, 0, (float[]){0, 0, 0, 1});
	c->shield->node.data = c;
	wlr_scene_node_set_enabled(&c->shield->node, 0);
	if (foreign_toplevel_list) {
		struct wlr_ext_foreign_toplevel_handle_v1_state toplevel_state = {
			.app_id = client_get_appid(c),
			.title = client_get_title(c),
		};
		c->ext_toplevel = wlr_ext_foreign_toplevel_handle_v1_create(
				foreign_toplevel_list, &toplevel_state);
		if (c->ext_toplevel) {
			c->ext_toplevel->data = c;
		}
	}
	if ((c->capture_scene = wlr_scene_create()))
		wlr_scene_surface_create(&c->capture_scene->tree, client_surface(c));

	/* Initialize client geometry with room for border */
	client_set_tiled(c, WLR_EDGE_TOP | WLR_EDGE_BOTTOM | WLR_EDGE_LEFT | WLR_EDGE_RIGHT);
	c->geom.width += 2 * c->bw;
	c->geom.height += 2 * c->bw;
	if (client_is_x11(c)) {
		int x = c->geom.x - (int)c->bw, y = c->geom.y - (int)c->bw;
		c->geom.x = c->geom.x < sgeom.x ? x : MAX(x, sgeom.x);
		c->geom.y = c->geom.y < sgeom.y ? y : MAX(y, sgeom.y);
	}

	/* Insert this client into client lists. */
	wl_list_insert(&clients, &c->link);
	wl_list_insert(&fstack, &c->flink);

	/* wasp: if this is a freshly-spawned scratchpad client we're waiting
	 * on (see togglescratchpad()), mark it isfloating *now*, before
	 * applyrules()/setmon() below ever run -- otherwise, for the brief
	 * moment between setmon() assigning its tags and the scratchpad-claim
	 * block further down actually calling setfloating(c, 1), arrange()'s
	 * tile() pass sees isfloating still false and treats it as an
	 * ordinary tiled client, resizing it to fill the whole monitor -- a
	 * third, wrong target sandwiched between the client's own natural
	 * size and the real scratchpad box. Always instant/imperceptible
	 * without animations; with wasp.animations on, that wrong target
	 * corrupts the OPEN tween's own start box, visible as a garbled,
	 * non-uniformly-stretched zoom-in (confirmed live, 2026-08-14 --
	 * more visible at a fractional output scale, where the client also
	 * takes measurably longer to settle, but present regardless of
	 * scale). */
	if (pending_scratchpad_name && selmon
			&& !strcmp(client_get_appid(c), pending_scratchpad_appid))
		c->isfloating = 1;

	/* Set initial monitor, tags, floating status, and focus:
	 * we always consider floating, clients that have parent and thus
	 * we set the same tags and monitor as its parent.
	 * If there is no parent, apply rules */
	if ((p = client_get_parent(c))) {
		c->isfloating = 1;
		setmon(c, p->mon, p->tags);
		placefloating(c, p, 0);
	} else {
		applyrules(c);
	}

	/* wasp: claim a freshly-spawned scratchpad client (see
	 * togglescratchpad()) and show it immediately, on top of whatever
	 * applyrules() above just did -- one press of its keybind both spawns
	 * and reveals it, no second press needed. */
	if (pending_scratchpad_name && selmon
			&& !strcmp(client_get_appid(c), pending_scratchpad_appid)) {
		Scratchpad *sp = scratchpad_by_name(pending_scratchpad_name);
		c->scratchpad = pending_scratchpad_name;
		pending_scratchpad_name = NULL;
		pending_scratchpad_appid = NULL;
		c->mon = selmon;
		c->tags = selmon->tagset[selmon->seltags];
		setfloating(c, 1);
		if (sp)
			resize(c, scratchpadgeom(selmon, sp), 0);
	}

	drawbars();

unset_fullscreen:
	m = c->mon ? c->mon : xytomon(c->geom.x, c->geom.y);
	wl_list_for_each(w, &clients, link) {
		if (w != c && w != p && w->isfullscreen && m == w->mon && (w->tags & c->tags))
			setfullscreen(w, 0);
	}
}

void
maximizenotify(struct wl_listener *listener, void *data)
{
	/* This event is raised when a client would like to maximize itself,
	 * typically because the user clicked on the maximize button on
	 * client-side decorations. dwl doesn't support maximization, but
	 * to conform to xdg-shell protocol we still must send a configure.
	 * Since xdg-shell protocol v5 we should ignore request of unsupported
	 * capabilities, just schedule a empty configure when the client uses <5
	 * protocol version
	 * wlr_xdg_surface_schedule_configure() is used to send an empty reply. */
	Client *c = wl_container_of(listener, c, maximize);
	if (c->surface.xdg->initialized
			&& wl_resource_get_version(c->surface.xdg->toplevel->resource)
					< XDG_TOPLEVEL_WM_CAPABILITIES_SINCE_VERSION)
		wlr_xdg_surface_schedule_configure(c->surface.xdg);
}

/* wasp: gaps -- gapsinner/gapsouter/gapsmart are Lua-driven (wasp.gaps,
 * see luaconfig.h/.c), consumed here by tile()/monocle()/dwindle(). */
static struct wlr_box
gappedarea(Monitor *m, int n)
{
	/* The usable area tile()/monocle()/dwindle() lay clients out within,
	 * instead of m->w directly -- insets it by the outer gap on all 4
	 * sides. gapsmart drops that inset when there's only one tiled window
	 * on screen (n == 1). Doesn't touch m->w itself; the bar and
	 * everything else still gets the ungapped value. */
	struct wlr_box b = m->w;
	int g = (gapsmart && n == 1) ? 0 : (int)gapsouter;

	b.x += g;
	b.y += g;
	b.width -= 2 * g;
	b.height -= 2 * g;
	return b;
}

static struct wlr_box
insetgap(struct wlr_box b)
{
	/* Insets a single client's slot by half the inner gap on each side --
	 * two adjacent windows that both get this end up gapsinner pixels
	 * apart in total. */
	int g = (int)gapsinner / 2;

	b.x += g;
	b.y += g;
	b.width -= 2 * g;
	b.height -= 2 * g;
	return b;
}

int
monocle(Monitor *m, uint32_t mask, PlaceClient place, void *data)
{
	Client *c;
	int n = 0;
	struct wlr_box area;

	wl_list_for_each(c, &clients, link)
		if ((c->mon == m && (c->tags & mask)) && !c->isfloating && !c->isfullscreen)
			n++;
	area = gappedarea(m, n);

	wl_list_for_each(c, &clients, link) {
		if (!(c->mon == m && (c->tags & mask)) || c->isfloating || c->isfullscreen)
			continue;
		place(c, area, data);
	}
	return n;
}

void
movestack(const Arg *arg)
{
	/* Adapted from dwl-patches' movestack patch: swaps the focused
	 * client's position in the tiling order (wasp.c's `clients` list, what
	 * tile()/monocle()/dwindle() walk) with the next/previous *visible*
	 * client, instead of just moving keyboard focus like focusstack()
	 * does. arg->i > 0 moves it later in the stack, < 0 moves it earlier.
	 * Reachable from config.lua as the "movestack" action. */
	Client *c, *sel = focustop(selmon);

	if (!sel || wl_list_length(&clients) <= 1)
		return;

	if (arg->i > 0) {
		wl_list_for_each(c, &sel->link, link) {
			if (&c->link == &clients) {
				c = wl_container_of(&clients, c, link);
				break; /* wrap past the sentinel node */
			}
			if (VISIBLEON(c, selmon) || &c->link == &clients)
				break; /* found it */
		}
	} else {
		wl_list_for_each_reverse(c, &sel->link, link) {
			if (&c->link == &clients) {
				c = wl_container_of(&clients, c, link);
				break; /* wrap past the sentinel node */
			}
			if (VISIBLEON(c, selmon) || &c->link == &clients)
				break; /* found it */
		}
		/* back up one client */
		c = wl_container_of(c->link.prev, c, link);
	}

	wl_list_remove(&sel->link);
	wl_list_insert(&c->link, &sel->link);
	arrange(selmon);
}

/* Nearest visible, tiled client of selmon in direction `dir`
 * (WLR_DIRECTION_*) of sel -- spatial, so independent of tiling order and
 * layout. A candidate must have its centre strictly past sel's centre in
 * that direction AND its extent must overlap sel's on the other axis (a
 * real neighbour, not a diagonal one -- so pressing "up" at the top edge
 * does nothing instead of jumping sideways). Closest by squared centre
 * distance wins. NULL if nothing fits. */
static Client *
dirclient(Client *sel, int dir)
{
	Client *c, *best = NULL;
	int sx = sel->geom.x + sel->geom.width / 2;
	int sy = sel->geom.y + sel->geom.height / 2;
	double d, bestd = 0;

	wl_list_for_each(c, &clients, link) {
		int cx, cy, overlap;
		if (c == sel || !VISIBLEON(c, selmon) || c->isfloating)
			continue;
		cx = c->geom.x + c->geom.width / 2;
		cy = c->geom.y + c->geom.height / 2;
		switch (dir) {
		case WLR_DIRECTION_LEFT:  if (cx >= sx) continue; break;
		case WLR_DIRECTION_RIGHT: if (cx <= sx) continue; break;
		case WLR_DIRECTION_UP:    if (cy >= sy) continue; break;
		case WLR_DIRECTION_DOWN:  if (cy <= sy) continue; break;
		default: return NULL;
		}
		if (dir == WLR_DIRECTION_LEFT || dir == WLR_DIRECTION_RIGHT)
			overlap = c->geom.y < sel->geom.y + sel->geom.height
					&& sel->geom.y < c->geom.y + c->geom.height;
		else
			overlap = c->geom.x < sel->geom.x + sel->geom.width
					&& sel->geom.x < c->geom.x + c->geom.width;
		if (!overlap)
			continue;
		d = (double)(cx - sx) * (cx - sx) + (double)(cy - sy) * (cy - sy);
		if (!best || d < bestd) {
			best = c;
			bestd = d;
		}
	}
	return best;
}

void
focusdir(const Arg *arg)
{
	/* Spatial focus: arg->i is WLR_DIRECTION_LEFT/RIGHT/UP/DOWN.
	 * Idea borrowed from vindle (tinyopsec/vindle). */
	Client *sel = focustop(selmon), *c;
	if (!sel || sel->isfloating || (sel->isfullscreen && !client_has_children(sel)))
		return;
	if ((c = dirclient(sel, arg->i)))
		focusclient(c, 1);
}

void
swapdir(const Arg *arg)
{
	/* Like focusdir(), but swaps the focused client's place in the
	 * tiling order (`clients`) with the neighbour found, so the layout
	 * re-flows them into each other's slots. Focus stays on the
	 * moved window. */
	Client *sel = focustop(selmon), *c;
	struct wl_list mark;
	if (!sel || sel->isfloating || sel->isfullscreen)
		return;
	if (!(c = dirclient(sel, arg->i)))
		return;
	/* `mark` holds c's slot while c takes sel's, then sel takes the mark */
	wl_list_insert(c->link.prev, &mark);
	wl_list_remove(&c->link);
	wl_list_insert(sel->link.prev, &c->link);
	wl_list_remove(&sel->link);
	wl_list_insert(&mark, &sel->link);
	wl_list_remove(&mark);
	arrange(selmon);
}

void
motionabsolute(struct wl_listener *listener, void *data)
{
	/* This event is forwarded by the cursor when a pointer emits an _absolute_
	 * motion event, from 0..1 on each axis. This happens, for example, when
	 * wlroots is running under a Wayland window rather than KMS+DRM, and you
	 * move the mouse over the window. You could enter the window from any edge,
	 * so we have to warp the mouse there. Also, some hardware emits these events. */
	struct wlr_pointer_motion_absolute_event *event = data;
	double lx, ly, dx, dy;

	if (!event->time_msec) /* this is 0 with virtual pointers */
		wlr_cursor_warp_absolute(cursor, &event->pointer->base, event->x, event->y);

	wlr_cursor_absolute_to_layout_coords(cursor, &event->pointer->base, event->x, event->y, &lx, &ly);
	dx = lx - cursor->x;
	dy = ly - cursor->y;
	motionnotify(event->time_msec, &event->pointer->base, dx, dy, dx, dy);
}

char **
monoff(struct wlr_output *wlr_output)
{
	char **name;
	wl_array_for_each(name, &offmons) {
		if (!strcmp(*name, wlr_output->name))
			return name;
	}
	return NULL;
}

void
motionnotify(uint32_t time, struct wlr_input_device *device, double dx, double dy,
		double dx_unaccel, double dy_unaccel)
{
	int nx, ny;
	double sx = 0, sy = 0, sx_confined, sy_confined;
	Client *c = NULL, *w = NULL;
	LayerSurface *l = NULL, *focusedl = NULL;
	struct wlr_surface *surface = NULL;
	struct wlr_pointer_constraint_v1 *constraint;

	if (overview.mon) {
		if (time) {
			wlr_cursor_move(cursor, device, dx, dy);
			wlr_idle_notifier_v1_notify_activity(idle_notifier, seat);
		}
		overview_motion();
		return;
	}

	/* Find the client under the pointer and send the event along. */
	xytonode(cursor->x, cursor->y, &surface, &c, &l, &sx, &sy);

	if (cursor_mode == CurPressed && !seat->drag
			&& surface != seat->pointer_state.focused_surface
			&& toplevel_from_wlr_surface(seat->pointer_state.focused_surface, &w, &focusedl) >= 0) {
		c = w;
		surface = seat->pointer_state.focused_surface;
		sx = cursor->x - (focusedl ? focusedl->scene->node.x : w->geom.x);
		sy = cursor->y - (focusedl ? focusedl->scene->node.y : w->geom.y);
	}

	/* time is 0 in internal calls meant to restore pointer focus. */
	if (time) {
		wlr_relative_pointer_manager_v1_send_relative_motion(
				relative_pointer_mgr, seat, (uint64_t)time * 1000,
				dx, dy, dx_unaccel, dy_unaccel);

		wl_list_for_each(constraint, &pointer_constraints->constraints, link)
			cursorconstrain(constraint);

		if (active_constraint && cursor_mode != CurResize && cursor_mode != CurMove) {
			toplevel_from_wlr_surface(active_constraint->surface, &c, NULL);
			if (c && active_constraint->surface == seat->pointer_state.focused_surface) {
				sx = cursor->x - c->geom.x - c->bw;
				sy = cursor->y - c->geom.y - c->bw;
				if (wlr_region_confine(&active_constraint->region, sx, sy,
						sx + dx, sy + dy, &sx_confined, &sy_confined)) {
					dx = sx_confined - sx;
					dy = sy_confined - sy;
				}

				if (active_constraint->type == WLR_POINTER_CONSTRAINT_V1_LOCKED)
					return;
			}
		}

		wlr_cursor_move(cursor, device, dx, dy);
		wlr_idle_notifier_v1_notify_activity(idle_notifier, seat);

		/* Update selmon (even while dragging a window) */
		if (sloppyfocus)
			selmon = xytomon(cursor->x, cursor->y);
	}

	/* Update drag icon's position */
	wlr_scene_node_set_position(&drag_icon->node, (int)round(cursor->x), (int)round(cursor->y));

	/* If we are currently grabbing the mouse, handle and return */
	if (cursor_mode == CurMove) {
		/* Move the grabbed client to the new position. */
		nx = (int)round(cursor->x) - grabcx;
		ny = (int)round(cursor->y) - grabcy;
		if (abs(selmon->w.x - nx) < (int)snap)
			nx = selmon->w.x;
		else if (abs((selmon->w.x + selmon->w.width) - (nx + grabc->geom.width)) < (int)snap)
			nx = selmon->w.x + selmon->w.width - grabc->geom.width;
		if (abs(selmon->w.y - ny) < (int)snap)
			ny = selmon->w.y;
		else if (abs((selmon->w.y + selmon->w.height) - (ny + grabc->geom.height)) < (int)snap)
			ny = selmon->w.y + selmon->w.height - grabc->geom.height;
		resize(grabc, (struct wlr_box){.x = nx, .y = ny,
			.width = grabc->geom.width, .height = grabc->geom.height}, 1);
		return;
	} else if (cursor_mode == CurResize) {
		resize(grabc, (struct wlr_box){.x = grabc->geom.x, .y = grabc->geom.y,
			.width = (int)round(cursor->x) - grabc->geom.x, .height = (int)round(cursor->y) - grabc->geom.y}, 1);
		return;
	}

	/* If there's no client surface under the cursor, set the cursor image to a
	 * default. This is what makes the cursor image appear when you move it
	 * off of a client or over its border. */
	if (!surface && !seat->drag)
		wlr_cursor_set_xcursor(cursor, cursor_mgr, "default");

	pointerfocus(c, l, surface, sx, sy, time);
}

void
motionrelative(struct wl_listener *listener, void *data)
{
	/* This event is forwarded by the cursor when a pointer emits a _relative_
	 * pointer motion event (i.e. a delta) */
	struct wlr_pointer_motion_event *event = data;
	/* The cursor doesn't move unless we tell it to. The cursor automatically
	 * handles constraining the motion to the output layout, as well as any
	 * special configuration applied for the specific input device which
	 * generated the event. You can pass NULL for the device if you want to move
	 * the cursor around without any input. */
	motionnotify(event->time_msec, &event->pointer->base, event->delta_x, event->delta_y,
			event->unaccel_dx, event->unaccel_dy);
}

void
moveresize(const Arg *arg)
{
	if (cursor_mode != CurNormal && cursor_mode != CurPressed)
		return;
	xytonode(cursor->x, cursor->y, NULL, &grabc, NULL, NULL, NULL);
	if (!grabc || client_is_unmanaged(grabc) || grabc->isfullscreen)
		return;

	/* Float the window and tell motionnotify to grab it */
	setfloating(grabc, 1);
	switch (cursor_mode = arg->ui) {
	case CurMove:
		grabcx = (int)round(cursor->x) - grabc->geom.x;
		grabcy = (int)round(cursor->y) - grabc->geom.y;
		wlr_cursor_set_xcursor(cursor, cursor_mgr, "all-scroll");
		break;
	case CurResize:
		/* Doesn't work for X11 output - the next absolute motion event
		 * returns the cursor to where it started */
		wlr_cursor_warp_closest(cursor, NULL,
				grabc->geom.x + grabc->geom.width,
				grabc->geom.y + grabc->geom.height);
		wlr_cursor_set_xcursor(cursor, cursor_mgr, "se-resize");
		break;
	}
}

void
outputmgrapply(struct wl_listener *listener, void *data)
{
	struct wlr_output_configuration_v1 *config = data;
	outputmgrapplyortest(config, 0);
}

void
outputmgrapplyortest(struct wlr_output_configuration_v1 *config, int test)
{
	/*
	 * Called when a client such as wlr-randr requests a change in output
	 * configuration. This is only one way that the layout can be changed,
	 * so any Monitor information should be updated by updatemons() after an
	 * output_layout.change event, not here.
	 */
	struct wlr_output_configuration_head_v1 *config_head;
	size_t states_len, i;
	struct wlr_output_swapchain_manager swapchain_manager;
	struct wlr_backend_output_state *states = NULL;
	int ok = 0;

	/* backend is NULL once backenddestroy() has run */
	if (!backend || !(states =
			wlr_output_configuration_v1_build_state(config, &states_len))) {
		wlr_output_configuration_v1_send_failed(config);
		return;
	}

	wlr_output_swapchain_manager_init(&swapchain_manager, backend);

	ok = wlr_output_swapchain_manager_prepare(&swapchain_manager, states, states_len);
	if (!ok || test)
		goto out;

	for (i = 0; i < states_len; i++) {
		struct wlr_swapchain *swapchain = wlr_output_swapchain_manager_get_swapchain(
				&swapchain_manager, states[i].output);
		if (swapchain && !states[i].output->enabled)
			wlr_output_state_set_buffer(&states[i].base, wlr_swapchain_acquire(swapchain));
	}

	if (!(ok = wlr_backend_commit(backend, states, states_len)))
		goto out;

	wlr_output_swapchain_manager_apply(&swapchain_manager);

	wl_list_for_each(config_head, &config->heads, link) {
		struct wlr_output *wlr_output = config_head->state.output;
		Monitor *m = wlr_output->data;

		/* Ensure displays previously disabled by wlr-output-power-management-v1
		 * are properly handled*/
		m->asleep = 0;
		setmonoff(wlr_output, !config_head->state.enabled);

		/* Don't move monitors if position wouldn't change. This avoids
		 * wlroots marking the output as manually configured.
		 * wlr_output_layout_add does not like disabled outputs */
		if (config_head->state.enabled
				&& (m->m.x != config_head->state.x || m->m.y != config_head->state.y
					|| !wlr_output_layout_get(output_layout, wlr_output))) {
			wlr_output_layout_add(output_layout, wlr_output,
					config_head->state.x, config_head->state.y);
		}
	}

out:
	wlr_output_swapchain_manager_finish(&swapchain_manager);
	for (i = 0; i < states_len; i++)
		wlr_output_state_finish(&states[i].base);

	free(states);

	if (ok)
		wlr_output_configuration_v1_send_succeeded(config);
	else
		wlr_output_configuration_v1_send_failed(config);
	wlr_output_configuration_v1_destroy(config);

	/* https://codeberg.org/dwl/dwl/issues/577 */
	updatemons(NULL, NULL);
}

void
outputmgrtest(struct wl_listener *listener, void *data)
{
	struct wlr_output_configuration_v1 *config = data;
	outputmgrapplyortest(config, 1);
}

void
pointerfocus(Client *c, LayerSurface *l, struct wlr_surface *surface, double sx, double sy,
		uint32_t time)
{
	struct timespec now;

	if (surface != seat->pointer_state.focused_surface && sloppyfocus && time) {
		if (c && (!client_is_unmanaged(c) || client_wants_focus(c))) {
			focusclient(c, 0);
		} else if (l && l->layer_surface->current.keyboard_interactive) {
			focusclient(NULL, 0);
			client_notify_enter(l->layer_surface->surface, wlr_seat_get_keyboard(seat));
		}
	}

	/* If surface is NULL, clear pointer focus */
	if (!surface) {
		wlr_seat_pointer_notify_clear_focus(seat);
		return;
	}

	if (!time) {
		clock_gettime(CLOCK_MONOTONIC, &now);
		time = now.tv_sec * 1000 + now.tv_nsec / 1000000;
	}

	/* Let the client know that the mouse cursor has entered one
	 * of its surfaces, and make keyboard focus follow if desired.
	 * wlroots makes this a no-op if surface is already focused */
	wlr_seat_pointer_notify_enter(seat, surface, sx, sy);
	wlr_seat_pointer_notify_motion(seat, time, sx, sy);
}

void
powermgrsetmode(struct wl_listener *listener, void *data)
{
	struct wlr_output_power_v1_set_mode_event *event = data;
	struct wlr_output_state state = {0};
	Monitor *m = event->output->data;

	if (!m)
		return;

	m->gamma_lut_changed = 1; /* Reapply gamma LUT when re-enabling the output */
	wlr_output_state_set_enabled(&state, event->mode);
	/* The output was reconnected while off and was never modeset */
	if (event->mode && !m->wlr_output->current_mode)
		wlr_output_state_set_mode(&state, wlr_output_preferred_mode(m->wlr_output));
	setmonoff(m->wlr_output, !event->mode);
	wlr_output_commit_state(m->wlr_output, &state);

	m->asleep = !event->mode;
	updatemons(NULL, NULL);
}

void
quit(const Arg *arg)
{
	wl_display_terminate(dpy);
}

void
noaction(const Arg *arg)
{
}

void
reload(const Arg *arg)
{
	/* Re-reads config.lua and re-applies whatever of it can take effect
	 * without a restart: gaps and animations (wasp.animations -- arrange()/
	 * resize() already read the animations_enable/animdur_.../animtype_...
	 * globals live, same as gapsinner/gapsouter/gapsmart, nothing extra
	 * needed there either -- load_animations() also rebakes the easing
	 * lookup tables, see init_anim_curves()), the bar's visibility/
	 * position/colors, every existing client's
	 * border color, the root background, and keyboard repeat speed + xkb
	 * layout. Keybindings too, for free -- keybinding()'s dispatch loop
	 * already walks the live keys[]/nkeys globals on every keypress.
	 * NOT yet live: border *width* on already-mapped clients (would need
	 * a resize()/geometry recompute per client, not just a color swap) --
	 * see NOTES.md. wasp.border.radius is the same story (picked up by
	 * the next real geometry write any given client happens to get, not
	 * forced immediately) -- and wasp.blur.enable flipping on/off only
	 * affects clients mapped *after* the reload, since the blur node
	 * itself is only ever created in mapnotify(), not retrofitted onto
	 * an already-open client. wasp.blur's *look* parameters
	 * (radius/passes/noise/...) genuinely are live for any blur node
	 * that already exists, via the wlr_scene_set_blur_data() call below
	 * -- global scene-wide state, not per-client. Also live:
	 * wasp.monitors' `scale` (see below), though
	 * not the rest of a monrules[] entry -- mfact/nmaster/layout/
	 * transform/x/y stay createmon()-time-only, same as they always
	 * were. */
	Monitor *m;
	Client *c;
	size_t ri;
	int rescaled = 0;

	waspconfig_load();

	if (kb_group) {
		struct xkb_context *context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
		struct xkb_keymap *keymap = context
			? xkb_keymap_new_from_names(context, &xkb_rules, XKB_KEYMAP_COMPILE_NO_FLAGS)
			: NULL;
		if (keymap) {
			wlr_keyboard_set_keymap(&kb_group->wlr_group->keyboard, keymap);
			xkb_keymap_unref(keymap);
		}
		if (context)
			xkb_context_unref(context);
		wlr_keyboard_set_repeat_info(&kb_group->wlr_group->keyboard, repeat_rate, repeat_delay);
	}

	if (root_bg)
		wlr_scene_rect_set_color(root_bg, rootcolor);

	wlr_scene_set_blur_data(scene, (int)blur_passes, (int)blur_radius,
			blur_noise, blur_brightness, blur_contrast, blur_saturation);

	wl_list_for_each(c, &clients, link) {
		if (c->isurgent)
			client_set_border_color(c, (float[])COLOR(colors[SchemeUrg][ColBorder]));
		else if (c == focustop(c->mon))
			client_set_border_color(c, (float[])COLOR(colors[SchemeSel][ColBorder]));
		else
			client_set_border_color(c, (float[])COLOR(colors[SchemeNorm][ColBorder]));
	}

	/* wasp.monitors' `scale` -- see luaconfig.h's own comment on
	 * MonitorRule for why only this one field re-applies here. First
	 * matching rule per monitor, same as createmon(). updatemons() once
	 * afterward (not per-monitor) since a scale change resizes m->m/m->w
	 * via the output_layout, and the updatebar()/arrange() loop right
	 * below needs that already settled, not stale. */
	wl_list_for_each(m, &mons, link) {
		for (ri = 0; ri < nmonrules; ri++) {
			const MonitorRule *r = &monrules[ri];
			if (!r->name || strstr(m->wlr_output->name, r->name)) {
				if (m->wlr_output->scale != r->scale) {
					struct wlr_output_state state = {0};
					wlr_output_state_set_scale(&state, r->scale);
					wlr_output_commit_state(m->wlr_output, &state);
					rescaled = 1;
				}
				break;
			}
		}
	}
	if (rescaled)
		updatemons(NULL, NULL);

	wl_list_for_each(m, &mons, link) {
		updatebar(m);
		arrangelayers(m); /* usable-area/bar-toggle re-arrange, if it changed */
		arrange(m);        /* unconditional, so a gaps-only change re-flows too */
	}
	drawbars();
}

/* The overview's scene holds client buffers independently of the live tag
 * trees. Browsing neither arranges those trees nor configures their clients. */
struct OverviewPreview {
	struct wlr_scene_tree *tree;
	struct wlr_box from, to, clip;
};

static void
overview_damage(Monitor *m)
{
	if (!overview.mon || (m && m != overview.mon))
		return;
	overview.dirty = true;
	wlr_output_schedule_frame(overview.mon->wlr_output);
}

static void
overview_clear_press(void)
{
	overview.pressed = NULL;
	overview.press_tag = -1;
	overview.dragging = false;
	if (overview.drag_preview)
		wlr_scene_node_destroy(&overview.drag_preview->node);
	overview.drag_preview = NULL;
}

static void
overview_dismiss(void)
{
	if (!overview.mon)
		return;
	overview.mon = NULL;
	overview_clear_press();
	overview.scroll = 0;
	if (overview.tree)
		wlr_scene_node_destroy(&overview.tree->node);
	overview.tree = NULL;
}

static void
toggleoverview(const Arg *arg)
{
	uint32_t mask;
	if (overview.mon) {
		overview_dismiss();
		motionnotify(0, NULL, 0, 0, 0, 0);
		return;
	}
	if (locked || !selmon || !selmon->wlr_output->enabled
			|| wlr_box_empty(&selmon->w) || cursor_mode != CurNormal
			|| seat->pointer_state.button_count || seat->drag
			|| wlr_seat_pointer_has_grab(seat) || wlr_seat_keyboard_has_grab(seat)
			|| wlr_seat_touch_has_grab(seat))
		return;

	overview.mon = selmon;
	mask = selmon->tagset[selmon->seltags] & TAGMASK;
	overview.selected = mask ? __builtin_ctz(mask) : 0;
	if (active_constraint) {
		struct wlr_pointer_constraint_v1 *constraint = active_constraint;
		active_constraint = NULL;
		wlr_pointer_constraint_v1_send_deactivated(constraint);
	}
	wlr_seat_pointer_notify_clear_focus(seat);
	wlr_cursor_set_xcursor(cursor, cursor_mgr, "default");
	overview_damage(selmon);
}

static struct wlr_scene_rect *
overview_rect(struct wlr_scene_tree *tree, const struct wlr_box *box, const float color[4])
{
	struct wlr_scene_rect *rect = wlr_scene_rect_create(tree, box->width, box->height, color);
	wlr_scene_node_set_position(&rect->node, box->x, box->y);
	return rect;
}

/* Map both endpoints so adjacent surface buffers share a pixel edge. */
static struct wlr_box
overview_project(struct wlr_box box, struct wlr_box from, struct wlr_box to)
{
	double sx = (double)to.width / from.width, sy = (double)to.height / from.height;
	int x = (int)lround((box.x - from.x) * sx);
	int y = (int)lround((box.y - from.y) * sy);
	return (struct wlr_box){
		to.x + x, to.y + y,
		(int)lround((box.x + box.width - from.x) * sx) - x,
		(int)lround((box.y + box.height - from.y) * sy) - y,
	};
}

struct OverviewSample {
	struct wlr_surface *surface;
	uint32_t sequence;
	struct wl_listener sample, node_destroy, surface_destroy;
};

static void
overview_sample_buffer(struct wl_listener *listener, void *data)
{
	struct OverviewSample *sample = wl_container_of(listener, sample, sample);
	const struct wlr_scene_output_sample_event *event = data;
	struct wlr_linux_drm_syncobj_surface_v1_state *sync;

	if (!event->release_timeline || !sample->surface
			|| sample->surface->current.seq != sample->sequence)
		return;
	sync = wlr_linux_drm_syncobj_v1_get_surface_state(sample->surface);
	if (sync)
		wlr_linux_drm_syncobj_v1_state_add_release_point(sync,
				event->release_timeline, event->release_point, event_loop);
}

static void
overview_sample_surface_destroy(struct wl_listener *listener, void *data)
{
	struct OverviewSample *sample = wl_container_of(listener, sample, surface_destroy);
	wl_list_remove(&sample->surface_destroy.link);
	wl_list_init(&sample->surface_destroy.link);
	sample->surface = NULL;
}

static void
overview_sample_node_destroy(struct wl_listener *listener, void *data)
{
	struct OverviewSample *sample = wl_container_of(listener, sample, node_destroy);
	wl_list_remove(&sample->surface_destroy.link);
	wl_list_remove(&sample->sample.link);
	wl_list_remove(&sample->node_destroy.link);
	free(sample);
}

static void
overview_buffer(struct wlr_scene_buffer *buffer, int sx, int sy, void *data)
{
	struct OverviewPreview *preview = data;
	struct wlr_scene_surface *ss = wlr_scene_surface_try_from_buffer(buffer);
	const struct wlr_alpha_modifier_surface_v1_state *alpha;
	struct wlr_linux_drm_syncobj_surface_v1_state *sync;
	struct wlr_buffer *backing = buffer->buffer;
	struct wlr_scene_buffer *clone;
	struct wlr_fbox source = buffer->src_box, crop;
	struct wlr_box dest, clipped;
	int width, height, transformed_width, transformed_height;
	double scale;
	struct fx_corner_radii corners;
	bool rotated = buffer->transform & WL_OUTPUT_TRANSFORM_90;

	if (!ss || !backing
			|| wlr_xdg_popup_try_from_wlr_surface(wlr_surface_get_root_surface(ss->surface)))
		return;
	width = backing->width;
	height = backing->height;
	transformed_width = rotated ? height : width;
	transformed_height = rotated ? width : height;
	dest = overview_project((struct wlr_box){ sx, sy,
			buffer->dst_width ? buffer->dst_width : transformed_width,
			buffer->dst_height ? buffer->dst_height : transformed_height },
			preview->from, preview->to);
	if (!wlr_box_intersection(&clipped, &dest, &preview->clip))
		return;

	if (wlr_fbox_empty(&source))
		source = (struct wlr_fbox){ 0, 0, width, height };
	/* The scene uses a source box in buffer coordinates. Crop in the
	 * transformed orientation first, then map that crop back. */
	wlr_fbox_transform(&source, &source, buffer->transform, width, height);
	crop = (struct wlr_fbox){
		source.x + (clipped.x - dest.x) * source.width / dest.width,
		source.y + (clipped.y - dest.y) * source.height / dest.height,
		clipped.width * source.width / dest.width,
		clipped.height * source.height / dest.height,
	};
	wlr_fbox_transform(&source, &crop, wlr_output_transform_invert(buffer->transform),
			transformed_width, transformed_height);

	clone = wlr_scene_buffer_create(preview->tree, NULL);
	sync = wlr_linux_drm_syncobj_v1_get_surface_state(ss->surface);
	wlr_scene_buffer_set_buffer_with_options(clone, backing, sync
			? &(struct wlr_scene_buffer_set_buffer_options){
				.wait_timeline = sync->acquire_timeline, .wait_point = sync->acquire_point,
			} : NULL);
	if (sync && sync->acquire_timeline) {
		/* A detached scene buffer must register its own GPU sampling
		 * with the commit's release fence. */
		struct OverviewSample *sample = ecalloc(1, sizeof(*sample));
		sample->surface = ss->surface;
		sample->sequence = ss->surface->current.seq;
		LISTEN(&clone->events.output_sample, &sample->sample, overview_sample_buffer);
		LISTEN(&clone->node.events.destroy, &sample->node_destroy, overview_sample_node_destroy);
		LISTEN(&ss->surface->events.destroy, &sample->surface_destroy, overview_sample_surface_destroy);
	}
	wlr_scene_node_set_position(&clone->node, clipped.x, clipped.y);
	wlr_scene_buffer_set_source_box(clone, &source);
	wlr_scene_buffer_set_dest_size(clone, clipped.width, clipped.height);
	wlr_scene_buffer_set_transform(clone, buffer->transform);
	wlr_scene_buffer_set_filter_mode(clone, buffer->filter_mode);
	alpha = wlr_alpha_modifier_v1_get_surface_state(ss->surface);
	if (alpha)
		wlr_scene_buffer_set_opacity(clone, (float)alpha->multiplier);
	scale = MIN((double)preview->to.width / preview->from.width,
			(double)preview->to.height / preview->from.height);
	corners = corner_radii_new(
		clipped.x == dest.x && clipped.y == dest.y ? (int)lround(scale * buffer->corners.top_left) : 0,
		clipped.width + clipped.x == dest.width + dest.x && clipped.y == dest.y
			? (int)lround(scale * buffer->corners.top_right) : 0,
		clipped.width + clipped.x == dest.width + dest.x && clipped.height + clipped.y == dest.height + dest.y
			? (int)lround(scale * buffer->corners.bottom_right) : 0,
		clipped.x == dest.x && clipped.height + clipped.y == dest.height + dest.y
			? (int)lround(scale * buffer->corners.bottom_left) : 0);
	wlr_scene_buffer_set_corner_radii(clone, corners);
	wlr_scene_buffer_set_transfer_function(clone, buffer->transfer_function);
	wlr_scene_buffer_set_primaries(clone, buffer->primaries);
	wlr_scene_buffer_set_color_encoding(clone, buffer->color_encoding);
	wlr_scene_buffer_set_color_range(clone, buffer->color_range);
}

static void
overview_place(Client *c, struct wlr_box box, void *data)
{
	applybounds(c, &box, &c->mon->w);
	c->overview_box = box;
}

static void
overview_window(struct wlr_scene_tree *tree, Client *c, struct wlr_box box,
		struct wlr_box clip, double scale)
{
	struct wlr_box visible, inner;
	struct OverviewPreview preview;
	struct wlr_scene_rect *border;
	int radius, bw;

	if (!wlr_box_intersection(&visible, &box, &clip))
		return;
	preview.tree = wlr_scene_tree_create(tree);
	preview.tree->node.data = c;
	bw = c->bw ? MAX(1, (int)lround(c->bw * scale)) : 0;
	radius = c->isfullscreen ? 0 : (int)lround(border_radius * scale);
	inner = (struct wlr_box){box.x + bw, box.y + bw, box.width - 2 * bw, box.height - 2 * bw};

	border = overview_rect(preview.tree, &visible,
			c->shield_when_capture ? c->shield->color : c->border->color);
	wlr_scene_rect_set_corner_radius(border, radius);
	if (c->shield_when_capture || wlr_box_empty(&inner))
		return;
	/* Keep the frame behind a transparent client, with a rounded opening
	 * for its buffers, even when a neighbouring card is partially visible. */
	wlr_scene_rect_set_clipped_region(border, (struct clipped_region){
		.area = { inner.x - visible.x, inner.y - visible.y, inner.width, inner.height },
		.corners = corner_radii_all(radius),
	});
	if (!wlr_box_intersection(&preview.clip, &inner, &visible))
		return;

	preview.from = (struct wlr_box){ c->scene_surface->node.x, c->scene_surface->node.y,
		MAX(1, c->border->width - 2 * (int)c->bw),
		MAX(1, c->border->height - 2 * (int)c->bw) };
	preview.to = inner;
	wlr_scene_node_for_each_buffer(&c->scene_surface->node, overview_buffer, &preview);
}

static void
overview_card(struct OverviewCard *card, Monitor *m, int index, struct wlr_box box)
{
	const int window_layers[] = { LyrTile, LyrFloat, LyrFS };
	uint32_t mask = 1u << index;
	const Layout *layout = m->lt[m->sellt];
	struct wlr_box outline = { box.x - 2, box.y - 2, box.width + 4, box.height + 4 };
	struct wlr_box visible;
	struct wlr_scene_node *node;
	Client *c, *fullscreen = NULL;
	size_t i;

	card->tag = index;
	card->tree = wlr_scene_tree_create(overview.tree);
	card->outline = NULL;
	if (wlr_box_intersection(&visible, &outline, &m->w))
		card->outline = overview_rect(card->tree, &visible, (float[])COLOR(colors[
				index == overview.selected ? SchemeSel : SchemeNorm][ColBorder]));
	if (!wlr_box_intersection(&card->box, &box, &m->w))
		return;
	overview_rect(card->tree, &card->box, (float[]){0.06f, 0.07f, 0.09f, 1.0f});

	wl_list_for_each(c, &fstack, flink) {
		if (c->mon != m || !(c->tags & mask))
			continue;
		c->overview_box = c->isfullscreen ? m->m : c->geom;
		if (!fullscreen && c->isfullscreen)
			fullscreen = c;
	}
	if (!fullscreen && layout->arrange && mask != m->tagset[m->seltags])
		layout->arrange(m, mask, overview_place, NULL);

	/* Follow the desktop's scene stacking, including floating dialogs
	 * belonging to the fullscreen client. */
	for (i = 0; i < LENGTH(window_layers); i++) {
		wl_list_for_each(node, &layers[window_layers[i]]->children, link) {
			c = node->data;
			if (!c || c->mon != m || !(c->tags & mask))
				continue;
			if (fullscreen && c != fullscreen && client_get_parent(c) != fullscreen)
				continue;
			overview_window(card->tree, c, overview_project(c->overview_box, m->m, box),
					card->box, (double)box.width / m->m.width);
		}
	}
}

static void
overview_refresh(void)
{
	Monitor *m = overview.mon;
	struct wlr_scene_tree *old_tree = overview.tree;
	struct wlr_box box;
	int index, spacing;

	if (!overview.dirty)
		return;
	if (wlr_box_empty(&m->w)) {
		overview_dismiss();
		motionnotify(0, NULL, 0, 0, 0, 0);
		return;
	}
	overview.dirty = false;
	overview.drag_preview = NULL; /* destroyed with old_tree */
	overview.tree = wlr_scene_tree_create(layers[LyrOverview]);
	wlr_scene_node_set_enabled(&overview.tree->node, false);
	overview_rect(overview.tree, &m->w,
			(float[]){ rootcolor[0] * 0.5f, rootcolor[1] * 0.5f, rootcolor[2] * 0.5f, 1.0f });

	box.width = MAX(1, (int)lround(m->w.width * 0.58));
	box.height = MAX(1, (int)lround(m->w.height * 0.58));
	box.x = m->w.x + (m->w.width - box.width) / 2;
	spacing = box.height + MAX(10, MIN(32, m->w.height / 32));
	overview.card_count = 0;
	for (index = MAX(0, overview.selected - 1);
			index <= MIN((int)LENGTH(tags) - 1, overview.selected + 1); index++) {
		box.y = m->w.y + (m->w.height - box.height) / 2 + (index - overview.selected) * spacing;
		overview_card(&overview.cards[overview.card_count++], m, index, box);
	}
	overview_motion();
	if (old_tree)
		wlr_scene_node_destroy(&old_tree->node);
	wlr_scene_node_set_enabled(&overview.tree->node, true);
}

static struct OverviewCard *
overview_card_at_pointer(void)
{
	size_t i;
	for (i = 0; i < overview.card_count; i++)
		if (wlr_box_contains_point(&overview.cards[i].box, cursor->x, cursor->y))
			return &overview.cards[i];
	return NULL;
}

static void
overview_update_drag_preview(Client *c)
{
	const struct wlr_box *area = &overview.mon->w;
	struct wlr_box *bounds = &overview.drag_bounds;
	bool visible = c && wlr_box_contains_point(&overview.mon->m, cursor->x, cursor->y)
			&& area->width >= 5 && area->height >= 5;
	int x, y;

	if (!visible) {
		if (overview.drag_preview) {
			wlr_scene_node_destroy(&overview.drag_preview->node);
			overview.drag_preview = NULL;
		}
		return;
	}

	if (!overview.drag_preview) {
		double scale = MIN(0.35, MIN((double)(area->width / 3) / c->geom.width,
				(double)(area->height / 3) / c->geom.height));
		struct wlr_box window = { 2, 2,
			MAX(1, (int)lround(c->geom.width * scale)),
			MAX(1, (int)lround(c->geom.height * scale)) };

		overview.drag_preview = wlr_scene_tree_create(overview.tree);
		wlr_scene_node_set_enabled(&overview.drag_preview->node, false);
		*bounds = (struct wlr_box){ 0, 0, window.width + 4, window.height + 4 };
		overview_rect(overview.drag_preview, bounds, (float[])COLOR(colors[SchemeSel][ColBorder]));
		overview_window(overview.drag_preview, c, window, window, scale);
	}

	/* Keep the pointer and the destination outline visible. Flip the
	 * preview to the other side of the pointer near the output edges. */
	x = (int)cursor->x + 14;
	y = (int)cursor->y + 18;
	if (x + bounds->width > area->x + area->width)
		x = (int)cursor->x - bounds->width - 14;
	if (y + bounds->height > area->y + area->height)
		y = (int)cursor->y - bounds->height - 18;
	x = MAX(area->x, MIN(x, area->x + area->width - bounds->width));
	y = MAX(area->y, MIN(y, area->y + area->height - bounds->height));
	wlr_scene_node_set_position(&overview.drag_preview->node, x, y);
	wlr_scene_node_set_enabled(&overview.drag_preview->node, true);
}

static void
overview_motion(void)
{
	struct OverviewCard *target = NULL;
	Client *c = overview.pressed;
	double dx = cursor->x - overview.press_x, dy = cursor->y - overview.press_y;
	size_t i;

	if (!overview.tree)
		return;
	if (overview.press_tag >= 0 && dx * dx + dy * dy >= 64)
		overview.dragging = true;
	if (c && (!overview.dragging || c->isfullscreen || c->mon != overview.mon
			|| !(c->tags & (1u << overview.press_tag))))
		c = NULL;
	if (c && (target = overview_card_at_pointer()) && target->tag == overview.press_tag)
		target = NULL;

	for (i = 0; i < overview.card_count; i++) {
		struct OverviewCard *card = &overview.cards[i];
		int scheme = card == target || card->tag == overview.selected ? SchemeSel : SchemeNorm;
		int column = card == target ? ColFg : ColBorder;
		if (card->outline)
			wlr_scene_rect_set_color(card->outline, (float[])COLOR(colors[scheme][column]));
	}
	overview_update_drag_preview(c);
}

static void
overview_select(int index)
{
	index = MAX(0, MIN((int)LENGTH(tags) - 1, index));
	if (index == overview.selected)
		return;
	overview.selected = index;
	overview_damage(overview.mon);
}

static void
overview_activate(int index, Client *c)
{
	Client *top;

	selmon = overview.mon;
	overview_dismiss();
	view(&(Arg){ .ui = 1u << index });
	top = focustop(selmon);
	if (c && VISIBLEON(c, selmon) && (!top || !top->isfullscreen || c == top
			|| client_get_parent(c) == top))
		focusclient(c, 1);
	motionnotify(0, NULL, 0, 0, 0, 0);
}

static bool
overview_key(xkb_keysym_t sym)
{
	switch (sym) {
	case XKB_KEY_Up:
		overview_select(overview.selected - 1);
		break;
	case XKB_KEY_Down:
		overview_select(overview.selected + 1);
		break;
	case XKB_KEY_Return:
	case XKB_KEY_KP_Enter:
		overview_activate(overview.selected, NULL);
		break;
	case XKB_KEY_Escape:
		toggleoverview(NULL);
		break;
	default:
		return false;
	}
	return true;
}

static bool
overview_button(uint32_t button, bool pressed)
{
	struct OverviewCard *card;
	struct wlr_scene_node *node;
	Client *c;
	int source_tag;
	bool dragging, tracked = button <= KEY_MAX && overview.buttons[button];

	/* The release of a button pressed here belongs to the overview even
	 * if it has already closed or the session locked in the meantime. */
	if (!overview.mon && (pressed || !tracked))
		return false;
	if (button <= KEY_MAX)
		overview.buttons[button] = pressed;
	if (!overview.mon || (!pressed && !tracked))
		return true;
	if (button != BTN_LEFT)
		return true;

	overview_refresh();
	if (!overview.mon)
		return true;
	card = overview_card_at_pointer();
	if (pressed) {
		overview_clear_press();
		overview.press_tag = card ? card->tag : -1;
		overview.press_x = cursor->x;
		overview.press_y = cursor->y;
		if (card) {
			node = wlr_scene_node_at(&card->tree->node, cursor->x, cursor->y, NULL, NULL);
			for (; node && node != &card->tree->node; node = &node->parent->node)
				if ((overview.pressed = node->data))
					break;
		}
		return true;
	}

	c = overview.pressed;
	source_tag = overview.press_tag;
	dragging = overview.dragging;
	overview_clear_press();
	overview_motion();
	if (card && source_tag >= 0) {
		uint32_t source = 1u << source_tag;
		if (c && (c->mon != overview.mon || !(c->tags & source)))
			c = NULL;
		if (card->tag == source_tag && !dragging) {
			overview_activate(card->tag, c);
		} else if (card->tag != source_tag && c && !c->isfullscreen && dragging) {
			/* A dwm-style tag move replaces the source bit only. */
			setclienttags(c, (c->tags & ~source) | (1u << card->tag));
			overview_select(card->tag);
		}
	}
	return true;
}

static void
overview_frame_done(struct wlr_surface *surface, int sx, int sy, void *data)
{
	wlr_surface_send_frame_done(surface, data);
}

struct OverviewSurface {
	struct wl_listener commit, destroy;
};

static void
overview_surface_commit(struct wl_listener *listener, void *data)
{
	struct wlr_surface *surface = data;
	Client *c = NULL;

	if (overview.mon && toplevel_from_wlr_surface(surface, &c, NULL) >= 0
			&& c && !client_is_unmanaged(c) && c->mon == overview.mon)
		overview_damage(c->mon);
}

static void
overview_surface_destroy(struct wl_listener *listener, void *data)
{
	struct OverviewSurface *surface = wl_container_of(listener, surface, destroy);
	wl_list_remove(&surface->commit.link);
	wl_list_remove(&surface->destroy.link);
	free(surface);
}

static void
overview_new_surface(struct wl_listener *listener, void *data)
{
	struct wlr_surface *surface = data;
	struct OverviewSurface *watch = ecalloc(1, sizeof(*watch));
	LISTEN(&surface->events.commit, &watch->commit, overview_surface_commit);
	LISTEN(&surface->events.destroy, &watch->destroy, overview_surface_destroy);
}

void
rendermon(struct wl_listener *listener, void *data)
{
	/* This function is called every time an output is ready to display a frame,
	 * generally at the output's refresh rate (e.g. 60Hz). */
	Monitor *m = wl_container_of(listener, m, frame);
	Client *c;
	struct timespec now;
	int more = 0;
	int ticked = 0;
	uint32_t t = now_ms();

	/* wasp: tick every animating client and closing-client snapshot once
	 * per output refresh, before the commit below, so a tween's new frame is what actually gets presented this
	 * pass (wasp.animations, see NOTES.md item 3). Every monitor's own
	 * frame event ticks the same global lists independently -- harmless
	 * with >1 monitor, since animate_client()/tick_closing_clients() are
	 * idempotent per elapsed wall-clock time, not per-call (same approach
	 * MangoWC itself uses). Throttled to ANIM_TICK_MIN_MS -- see its own
	 * comment -- and only *this* (real, un-throttled) pass re-arms another
	 * frame below, so a runaway frame-event rate isn't perpetuated by our
	 * own re-arming even if something upstream is still delivering frame
	 * events faster than that floor. An untouched commit/frame_done still
	 * happens below on every single call, throttled or not. */
	if (t - last_anim_tick_ms >= ANIM_TICK_MIN_MS) {
		last_anim_tick_ms = t;
		ticked = 1;
		wl_list_for_each(c, &clients, link)
			more = animate_client(c) || more;
		more = tick_closing_clients() || more;
	}

	if (overview.mon == m)
		overview_refresh();
	wlr_scene_output_commit(m->scene_output, NULL);

	/* Let clients know a frame has been rendered */
	clock_gettime(CLOCK_MONOTONIC, &now);
	wlr_scene_output_send_frame_done(m->scene_output, &now);
	/* Preview buffers have no scene-surface frame listeners. Keep the
	 * active tag's clients updating if the cards occlude their surfaces. */
	if (overview.mon == m)
		wl_list_for_each(c, &clients, link)
			if (VISIBLEON(c, m))
				wlr_surface_for_each_surface(client_surface(c), overview_frame_done, &now);

	/* wasp: re-arm for another frame while anything is still animating --
	 * gated on `ticked` (see ANIM_TICK_MIN_MS above) so a throttled pass
	 * doesn't perpetuate its own re-arming. */
	if (ticked && more)
		reschedule_all_outputs();
}

void
requestdecorationmode(struct wl_listener *listener, void *data)
{
	Client *c = wl_container_of(listener, c, set_decoration_mode);
	if (c->surface.xdg->initialized)
		wlr_xdg_toplevel_decoration_v1_set_mode(c->decoration,
				WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
}

void
requeststartdrag(struct wl_listener *listener, void *data)
{
	struct wlr_seat_request_start_drag_event *event = data;

	if (wlr_seat_validate_pointer_grab_serial(seat, event->origin,
			event->serial))
		wlr_seat_start_pointer_drag(seat, event->drag, event->serial);
	else
		wlr_data_source_destroy(event->drag->source);
}

void
requestmonstate(struct wl_listener *listener, void *data)
{
	struct wlr_output_event_request_state *event = data;
	wlr_output_commit_state(event->output, event->state);
	updatemons(NULL, NULL);
}

void
resize(Client *c, struct wlr_box geo, int interact)
{
	struct wlr_box *bbox;

	if (!c->mon || !client_surface(c)->mapped)
		return;

	bbox = interact ? &sgeom : &c->mon->w;

	if (!wlr_box_equal(&c->geom, &geo))
		overview_damage(c->mon);
	client_set_bounds(c, geo.width, geo.height);
	c->geom = geo;
	applybounds(c, &c->geom, bbox);

	/* Real XDG/X11 configure -- issued exactly once per relayout, not
	 * once per animation frame (this is a no-op if size hasn't changed).
	 * start_animation() below (wasp: wasp.animations, see NOTES.md item
	 * 3) handles the possibly-tweened *visual* scene-graph update
	 * separately -- see apply_client_geom(). */
	c->resize = client_set_size(c, c->geom.width - 2 * c->bw,
			c->geom.height - 2 * c->bw);

	start_animation(c);
}

void
run(char *startup_cmd)
{
	/* Add a Unix socket to the Wayland display. */
	const char *socket = wl_display_add_socket_auto(dpy);
	if (!socket)
		die("startup: display_add_socket_auto");
	setenv("WAYLAND_DISPLAY", socket, 1);

	/* Start the backend. This will enumerate outputs and inputs, become the DRM
	 * master, etc */
	if (!wlr_backend_start(backend))
		die("startup: backend_start");

	/* Now that the socket exists and the backend is started, run wasp.autostart
	 * (see autostartexec()) and the startup command */
	autostartexec();
	if (startup_cmd) {
		if ((child_pid = fork()) < 0)
			die("startup: fork:");
		if (child_pid == 0) {
			close(STDIN_FILENO);
			setsid();
			execl("/bin/sh", "/bin/sh", "-c", startup_cmd, NULL);
			die("startup: execl:");
		}
	}

	/* Mark stdout as non-blocking to avoid the startup script
	 * causing dwl to freeze when a user neither closes stdin
	 * nor consumes standard input in his startup script */

	if (fd_set_nonblock(STDOUT_FILENO) < 0)
		close(STDOUT_FILENO);

	drawbars();

	/* At this point the outputs are initialized, choose initial selmon based on
	 * cursor position, and set default cursor image */
	selmon = xytomon(cursor->x, cursor->y);

	/* TODO hack to get cursor to display in its initial location (100, 100)
	 * instead of (0, 0) and then jumping. Still may not be fully
	 * initialized, as the image/coordinates are not transformed for the
	 * monitor when displayed here */
	wlr_cursor_warp_closest(cursor, NULL, cursor->x, cursor->y);
	wlr_cursor_set_xcursor(cursor, cursor_mgr, "default");

	/* Run the Wayland event loop. This does not return until you exit the
	 * compositor. Starting the backend rigged up all of the necessary event
	 * loop configuration to listen to libinput events, DRM events, generate
	 * frame events at the refresh rate, and so on. */
	wl_display_run(dpy);
}

void
setcursor(struct wl_listener *listener, void *data)
{
	/* This event is raised by the seat when a client provides a cursor image */
	struct wlr_seat_pointer_request_set_cursor_event *event = data;
	/* If we're "grabbing" the cursor, don't use the client's image, we will
	 * restore it after "grabbing" sending a leave event, followed by a enter
	 * event, which will result in the client requesting set the cursor surface */
	if (cursor_mode != CurNormal && cursor_mode != CurPressed)
		return;
	/* This can be sent by any client, so we check to make sure this one
	 * actually has pointer focus first. If so, we can tell the cursor to
	 * use the provided surface as the cursor image. It will set the
	 * hardware cursor on the output that it's currently on and continue to
	 * do so as the cursor moves between outputs. */
	if (event->seat_client == seat->pointer_state.focused_client)
		wlr_cursor_set_surface(cursor, event->surface,
				event->hotspot_x, event->hotspot_y);
}

void
setcursorshape(struct wl_listener *listener, void *data)
{
	struct wlr_cursor_shape_manager_v1_request_set_shape_event *event = data;
	if (cursor_mode != CurNormal && cursor_mode != CurPressed)
		return;
	/* This can be sent by any client, so we check to make sure this one
	 * actually has pointer focus first. If so, we can tell the cursor to
	 * use the provided cursor shape. */
	if (event->seat_client == seat->pointer_state.focused_client)
		wlr_cursor_set_xcursor(cursor, cursor_mgr,
				wlr_cursor_shape_v1_name(event->shape));
}

void
setfloating(Client *c, int floating)
{
	Client *p = client_get_parent(c);
	c->isfloating = floating;
	/* If in floating layout do not change the client's layer */
	if (!c->mon || !client_surface(c)->mapped || !c->mon->lt[c->mon->sellt]->arrange)
		return;
	wlr_scene_node_reparent(&c->scene->node, layers[c->isfullscreen ||
			(p && p->isfullscreen) ? LyrFS
			: c->isfloating ? LyrFloat : LyrTile]);
	arrange(c->mon);
	drawbars();
}

void
setfullscreen(Client *c, int fullscreen)
{
	c->isfullscreen = fullscreen;
	if (!c->mon || !client_surface(c)->mapped)
		return;
	c->bw = fullscreen ? 0 : borderpx;
	client_set_fullscreen(c, fullscreen);
	wlr_scene_node_reparent(&c->scene->node, layers[c->isfullscreen
			? LyrFS : c->isfloating ? LyrFloat : LyrTile]);

	if (fullscreen) {
		c->prev = c->geom;
		resize(c, c->mon->m, 0);
	} else {
		/* restore previous size instead of arrange for floating windows since
		 * client positions are set by the user and cannot be recalculated */
		resize(c, c->prev, 0);
	}
	arrange(c->mon);
	drawbars();
}

void
setlayout(const Arg *arg)
{
	if (!selmon)
		return;
	if (!arg || !arg->v || arg->v != selmon->lt[selmon->sellt])
		selmon->sellt ^= 1;
	if (arg && arg->v)
		selmon->lt[selmon->sellt] = (Layout *)arg->v;
	strncpy(selmon->ltsymbol, selmon->lt[selmon->sellt]->symbol, sizeof(selmon->ltsymbol));
	arrange(selmon);
	drawbar(selmon);
}

/* arg > 1.0 will set mfact absolutely */
void
setmfact(const Arg *arg)
{
	float f;

	if (!arg || !selmon || !selmon->lt[selmon->sellt]->arrange)
		return;
	f = arg->f < 1.0f ? arg->f + selmon->mfact : arg->f - 1.0f;
	if (f < 0.1 || f > 0.9)
		return;
	selmon->mfact = f;
	arrange(selmon);
}

/* wasp: live output-scale inc/dec (niri/spitfire-style -- spitfire binds
 * this same idea to Mod+Shift+P/M, see wasp.monitors below for the
 * config-driven starting value + why reload() re-applies it but not the
 * rest of a monrules[] entry). arg->f is a relative delta, e.g. +0.25 or
 * -0.25 -- unlike setmfact() above there's no "absolute" spelling, scale
 * has no natural 0..1 range to disambiguate one from the other. Clamped
 * to a sane range; wlr_output_state_set_scale() itself doesn't validate. */
void
setscale(const Arg *arg)
{
	struct wlr_output_state state = {0};
	float newscale;

	if (!arg || !selmon)
		return;
	newscale = selmon->wlr_output->scale + arg->f;
	if (newscale < 0.25f)
		newscale = 0.25f;
	else if (newscale > 4.0f)
		newscale = 4.0f;

	wlr_output_state_set_scale(&state, newscale);
	wlr_output_commit_state(selmon->wlr_output, &state);
	updatemons(NULL, NULL);
}

void
setmon(Client *c, Monitor *m, uint32_t newtags)
{
	Monitor *oldmon = c->mon;

	if (oldmon == m)
		return;
	c->mon = m;
	c->prev = c->geom;

	/* Scene graph sends surface leave/enter events on move and resize */
	if (oldmon)
		arrange(oldmon);
	if (m) {
		/* Make sure window actually overlaps with the monitor */
		resize(c, c->geom, 0);
		c->tags = newtags ? newtags : m->tagset[m->seltags]; /* assign tags of target monitor */
		setfullscreen(c, c->isfullscreen); /* This will call arrange(c->mon) */
		setfloating(c, c->isfloating);
	}
	focusclient(focustop(selmon), 1);
}

void
setmonoff(struct wlr_output *wlr_output, int off)
{
	char **name = monoff(wlr_output), **last;

	if (off && !name && (name = wl_array_add(&offmons, sizeof(*name)))) {
		if (!(*name = strdup(wlr_output->name)))
			offmons.size -= sizeof(*name);
	} else if (!off && name) {
		free(*name);
		last = (char **)((char *)offmons.data + offmons.size) - 1;
		*name = *last;
		offmons.size -= sizeof(*name);
	}
}

void
setpsel(struct wl_listener *listener, void *data)
{
	/* This event is raised by the seat when a client wants to set the selection,
	 * usually when the user copies something. wlroots allows compositors to
	 * ignore such requests if they so choose, but in dwl we always honor them
	 */
	struct wlr_seat_request_set_primary_selection_event *event = data;
	wlr_seat_set_primary_selection(seat, event->source, event->serial);
}

void
setsel(struct wl_listener *listener, void *data)
{
	/* This event is raised by the seat when a client wants to set the selection,
	 * usually when the user copies something. wlroots allows compositors to
	 * ignore such requests if they so choose, but in dwl we always honor them
	 */
	struct wlr_seat_request_set_selection_event *event = data;
	wlr_seat_set_selection(seat, event->source, event->serial);
}

void
setup(void)
{
	int drm_fd, i, sig[] = {SIGCHLD, SIGINT, SIGTERM, SIGPIPE, SIGHUP};
	struct sigaction sa = {.sa_flags = SA_RESTART, .sa_handler = handlesig};
	sigemptyset(&sa.sa_mask);

	if (pipe(hup_pipe) < 0)
		die("pipe:");
	for (i = 0; i < 2; i++) {
		fcntl(hup_pipe[i], F_SETFD, FD_CLOEXEC);
		fcntl(hup_pipe[i], F_SETFL, O_NONBLOCK);
	}
	for (i = 0; i < (int)LENGTH(sig); i++)
		sigaction(sig[i], &sa, NULL);


	wlr_log_init(log_level, NULL);

	/* The Wayland display is managed by libwayland. It handles accepting
	 * clients from the Unix socket, managing Wayland globals, and so on. */
	dpy = wl_display_create();
	event_loop = wl_display_get_event_loop(dpy);

	/* The backend is a wlroots feature which abstracts the underlying input and
	 * output hardware. The autocreate option will choose the most suitable
	 * backend based on the current environment, such as opening an X11 window
	 * if an X11 server is running. */
	if (!(backend = wlr_backend_autocreate(event_loop, &session)))
		die("couldn't create backend");
	wl_signal_add(&backend->events.destroy, &backend_destroy);

	/* Initialize the scene graph used to lay out windows */
	scene = wlr_scene_create();
	/* wasp: global blur look parameters (wasp.blur, NOTES.md item 7) --
	 * not per-window, matches scenefx's own API shape; individual
	 * client/output blur nodes (mapnotify()/createmon()) just toggle
	 * whether blur happens at all, not how it looks. Harmless to set
	 * even with blur_enable off -- no node ever samples these values
	 * without a blur node to sample them for. Re-applied on hot-reload
	 * too, see reload(). */
	wlr_scene_set_blur_data(scene, (int)blur_passes, (int)blur_radius,
			blur_noise, blur_brightness, blur_contrast, blur_saturation);
	root_bg = wlr_scene_rect_create(&scene->tree, 0, 0, rootcolor);
	for (i = 0; i < NUM_LAYERS; i++)
		layers[i] = wlr_scene_tree_create(&scene->tree);
	drag_icon = wlr_scene_tree_create(&scene->tree);
	wlr_scene_node_place_below(&drag_icon->node, &layers[LyrBlock]->node);

	/* wasp: fx_renderer_create() (scenefx), not
	 * wlr_renderer_autocreate() -- drop-in, same WLR_RENDERER env var
	 * support underneath, but this is also what actually backs rounded
	 * corners/blur (wasp.border.radius/wasp.blur, see NOTES.md item 7).
	 * The renderer is responsible for defining the various pixel formats it
	 * supports for shared memory, this configures that for clients. */
	if (!(drw = fx_renderer_create(backend)))
		die("couldn't create renderer");
	wl_signal_add(&drw->events.lost, &gpu_reset);

	/* Create shm, drm and linux_dmabuf interfaces by ourselves.
	 * The simplest way is to call:
	 *      wlr_renderer_init_wl_display(drw);
	 * but we need to create the linux_dmabuf interface manually to integrate it
	 * with wlr_scene. */
	wlr_renderer_init_wl_shm(drw, dpy);

	if (wlr_renderer_get_texture_formats(drw, WLR_BUFFER_CAP_DMABUF)) {
		wlr_drm_create(dpy, drw);
		wlr_scene_set_linux_dmabuf_v1(scene,
				wlr_linux_dmabuf_v1_create_with_renderer(dpy, 5, drw));
	}

	if ((drm_fd = wlr_renderer_get_drm_fd(drw)) >= 0 && drw->features.timeline
			&& backend->features.timeline)
		wlr_linux_drm_syncobj_manager_v1_create(dpy, 1, drm_fd);

	/* Autocreates an allocator for us.
	 * The allocator is the bridge between the renderer and the backend. It
	 * handles the buffer creation, allowing wlroots to render onto the
	 * screen */
	if (!(alloc = wlr_allocator_autocreate(backend, drw)))
		die("couldn't create allocator");

	/* This creates some hands-off wlroots interfaces. The compositor is
	 * necessary for clients to allocate surfaces and the data device manager
	 * handles the clipboard. Each of these wlroots interfaces has room for you
	 * to dig your fingers in and play with their behavior if you want. Note that
	 * the clients cannot set the selection directly without compositor approval,
	 * see the setsel() function. */
	compositor = wlr_compositor_create(dpy, 6, drw);
	wl_signal_add(&compositor->events.new_surface, &new_overview_surface);
	wlr_subcompositor_create(dpy);
	wlr_data_device_manager_create(dpy);
	wlr_export_dmabuf_manager_v1_create(dpy);
	wlr_screencopy_manager_v1_create(dpy);
	/* wasp: modern screen-capture protocol (NOTES.md item 9) -- kept
	 * running side by side with the legacy whole-output-only pair just
	 * above, not replacing it (same choice MangoWC makes, and the safe
	 * one: wasp's own grim+Print keybind in examples/config.lua depends
	 * on wlr-screencopy working exactly as it does today).
	 * wlr_ext_output_image_capture_source_manager_v1 needs no signal
	 * hookup of its own -- it just answers "give me this output's
	 * capture source" requests directly, no new_request/new_session
	 * event to react to (unlike the per-toplevel manager below). */
	wlr_ext_output_image_capture_source_manager_v1_create(dpy, 1);
	if ((foreign_toplevel_list = wlr_ext_foreign_toplevel_list_v1_create(dpy, 1))
			&& (ext_toplevel_capture_mgr =
				wlr_ext_foreign_toplevel_image_capture_source_manager_v1_create(dpy, 1)))
		wl_signal_add(&ext_toplevel_capture_mgr->events.new_request,
				&new_toplevel_capture_request);
	if ((ext_image_copy_capture_mgr = wlr_ext_image_copy_capture_manager_v1_create(dpy, 1)))
		wl_signal_add(&ext_image_copy_capture_mgr->events.new_session,
				&image_copy_capture_new_session);
	wlr_data_control_manager_v1_create(dpy);
	wlr_ext_data_control_manager_v1_create(dpy, 1);
	wlr_primary_selection_v1_device_manager_create(dpy);
	wlr_viewporter_create(dpy);
	wlr_single_pixel_buffer_manager_v1_create(dpy);
	wlr_fractional_scale_manager_v1_create(dpy, 1);
	wlr_presentation_create(dpy, backend, 2);
	wlr_alpha_modifier_v1_create(dpy);

	/* Initializes the interface used to implement urgency hints */
	activation = wlr_xdg_activation_v1_create(dpy);
	wl_signal_add(&activation->events.request_activate, &request_activate);

	wlr_scene_set_gamma_control_manager_v1(scene, wlr_gamma_control_manager_v1_create(dpy));

	power_mgr = wlr_output_power_manager_v1_create(dpy);
	wl_signal_add(&power_mgr->events.set_mode, &output_power_mgr_set_mode);

	/* wasp: ext-workspace-v1 -- see the Monitor struct's own comment and
	 * createmon()/updateextworkspaces()/extworkspacecommit(). */
	if ((ext_workspace_mgr = wlr_ext_workspace_manager_v1_create(dpy, 1)))
		wl_signal_add(&ext_workspace_mgr->events.commit, &ext_workspace_commit);

	/* Creates an output layout, which is a wlroots utility for working with an
	 * arrangement of screens in a physical layout. */
	output_layout = wlr_output_layout_create(dpy);
	wl_signal_add(&output_layout->events.change, &layout_change);

    wlr_xdg_output_manager_v1_create(dpy, output_layout);

	/* Configure a listener to be notified when new outputs are available on the
	 * backend. */
	wl_list_init(&mons);
	wl_signal_add(&backend->events.new_output, &new_output);

	/* Set up our client lists, the xdg-shell and the layer-shell. The xdg-shell is a
	 * Wayland protocol which is used for application windows. For more
	 * detail on shells, refer to the article:
	 *
	 * https://drewdevault.com/2018/07/29/Wayland-shells.html
	 */
	wl_list_init(&clients);
	wl_list_init(&fstack);
	wl_list_init(&closing_clients);

	wl_array_init(&offmons);

	xdg_shell = wlr_xdg_shell_create(dpy, 6);
	wl_signal_add(&xdg_shell->events.new_toplevel, &new_xdg_toplevel);
	wl_signal_add(&xdg_shell->events.new_popup, &new_xdg_popup);

	layer_shell = wlr_layer_shell_v1_create(dpy, 4);
	wl_signal_add(&layer_shell->events.new_surface, &new_layer_surface);

	idle_notifier = wlr_idle_notifier_v1_create(dpy);

	idle_inhibit_mgr = wlr_idle_inhibit_v1_create(dpy);
	wl_signal_add(&idle_inhibit_mgr->events.new_inhibitor, &new_idle_inhibitor);

	session_lock_mgr = wlr_session_lock_manager_v1_create(dpy);
	wl_signal_add(&session_lock_mgr->events.new_lock, &new_session_lock);
	locked_bg = wlr_scene_rect_create(layers[LyrBlock], sgeom.width, sgeom.height,
			(float [4]){0.1f, 0.1f, 0.1f, 1.0f});
	wlr_scene_node_set_enabled(&locked_bg->node, 0);

	/* Use decoration protocols to negotiate server-side decorations */
	wlr_server_decoration_manager_set_default_mode(
			wlr_server_decoration_manager_create(dpy),
			WLR_SERVER_DECORATION_MANAGER_MODE_SERVER);
	xdg_decoration_mgr = wlr_xdg_decoration_manager_v1_create(dpy);
	wl_signal_add(&xdg_decoration_mgr->events.new_toplevel_decoration, &new_xdg_decoration);

	pointer_constraints = wlr_pointer_constraints_v1_create(dpy);
	wl_signal_add(&pointer_constraints->events.new_constraint, &new_pointer_constraint);

	relative_pointer_mgr = wlr_relative_pointer_manager_v1_create(dpy);

	/*
	 * Creates a cursor, which is a wlroots utility for tracking the cursor
	 * image shown on screen.
	 */
	cursor = wlr_cursor_create();
	wlr_cursor_attach_output_layout(cursor, output_layout);

	/* Creates an xcursor manager, another wlroots utility which loads up
	 * Xcursor themes to source cursor images from and makes sure that cursor
	 * images are available at all scale factors on the screen (necessary for
	 * HiDPI support). Scaled cursors will be loaded with each output. */
	cursor_mgr = wlr_xcursor_manager_create(NULL, 24);
	setenv("XCURSOR_SIZE", "24", 1);

	/*
	 * wlr_cursor *only* displays an image on screen. It does not move around
	 * when the pointer moves. However, we can attach input devices to it, and
	 * it will generate aggregate events for all of them. In these events, we
	 * can choose how we want to process them, forwarding them to clients and
	 * moving the cursor around. More detail on this process is described in
	 * https://drewdevault.com/2018/07/17/Input-handling-in-wlroots.html
	 *
	 * And more comments are sprinkled throughout the notify functions above.
	 */
	wl_signal_add(&cursor->events.motion, &cursor_motion);
	wl_signal_add(&cursor->events.motion_absolute, &cursor_motion_absolute);
	wl_signal_add(&cursor->events.button, &cursor_button);
	wl_signal_add(&cursor->events.axis, &cursor_axis);
	wl_signal_add(&cursor->events.frame, &cursor_frame);
	wl_signal_add(&cursor->events.swipe_begin, &cursor_swipe_begin);
	wl_signal_add(&cursor->events.swipe_update, &cursor_swipe_update);
	wl_signal_add(&cursor->events.swipe_end, &cursor_swipe_end);

	cursor_shape_mgr = wlr_cursor_shape_manager_v1_create(dpy, 1);
	wl_signal_add(&cursor_shape_mgr->events.request_set_shape, &request_set_cursor_shape);

	/*
	 * Configures a seat, which is a single "seat" at which a user sits and
	 * operates the computer. This conceptually includes up to one keyboard,
	 * pointer, touch, and drawing tablet device. We also rig up a listener to
	 * let us know when new input devices are available on the backend.
	 */
	wl_signal_add(&backend->events.new_input, &new_input_device);
	virtual_keyboard_mgr = wlr_virtual_keyboard_manager_v1_create(dpy);
	wl_signal_add(&virtual_keyboard_mgr->events.new_virtual_keyboard,
			&new_virtual_keyboard);
	virtual_pointer_mgr = wlr_virtual_pointer_manager_v1_create(dpy);
    wl_signal_add(&virtual_pointer_mgr->events.new_virtual_pointer,
            &new_virtual_pointer);

	seat = wlr_seat_create(dpy, "seat0");
	wl_signal_add(&seat->events.request_set_cursor, &request_cursor);
	wl_signal_add(&seat->events.request_set_selection, &request_set_sel);
	wl_signal_add(&seat->events.request_set_primary_selection, &request_set_psel);
	wl_signal_add(&seat->events.request_start_drag, &request_start_drag);
	wl_signal_add(&seat->events.start_drag, &start_drag);

	kb_group = createkeyboardgroup();
	wl_list_init(&kb_group->destroy.link);

	output_mgr = wlr_output_manager_v1_create(dpy);
	wl_signal_add(&output_mgr->events.apply, &output_mgr_apply);
	wl_signal_add(&output_mgr->events.test, &output_mgr_test);

	drwl_init();

	status_event_source = wl_event_loop_add_fd(wl_display_get_event_loop(dpy),
		STDIN_FILENO, WL_EVENT_READABLE, statusin, NULL);
	wl_event_loop_add_fd(event_loop, hup_pipe[0], WL_EVENT_READABLE, hupin, NULL);

	/* Make sure XWayland clients don't connect to the parent X server,
	 * e.g when running in the x11 backend or the wayland backend and the
	 * compositor has Xwayland support */
	unsetenv("DISPLAY");
#ifdef XWAYLAND
	/*
	 * Initialise the XWayland X server.
	 * It will be started when the first X client is started.
	 */
	if ((xwayland = wlr_xwayland_create(dpy, compositor, 1))) {
		wl_signal_add(&xwayland->events.ready, &xwayland_ready);
		wl_signal_add(&xwayland->events.new_surface, &new_xwayland_surface);

		setenv("DISPLAY", xwayland->display_name, 1);
	} else {
		fprintf(stderr, "failed to setup XWayland X server, continuing without it\n");
	}
#endif
}

void
spawn(const Arg *arg)
{
	/* arg->v == NULL falls back to termcmd -- lets static initializers
	 * (buttons[]'s ClkStatus middle-click, still a compile-time array)
	 * spawn "whatever the terminal is" without needing termcmd's *value*
	 * (a runtime-set global now, not a constant expression) at compile
	 * time. */
	char **argv = (char **)(arg->v ? arg->v : termcmd);
	if (fork() == 0) {
		close(STDIN_FILENO);
		open("/dev/null", O_RDWR);
		dup2(STDERR_FILENO, STDOUT_FILENO);
		setsid();
		execvp(argv[0], argv);
		die("wasp: execvp %s failed:", argv[0]);
	}
}

void
startdrag(struct wl_listener *listener, void *data)
{
	struct wlr_drag *drag = data;
	if (!drag->icon)
		return;

	drag->icon->data = &wlr_scene_drag_icon_create(drag_icon, drag->icon)->node;
	LISTEN_STATIC(&drag->icon->events.destroy, destroydragicon);
}

int
statusin(int fd, unsigned int mask, void *data)
{
	char status[256];
	ssize_t n;

	if (mask & WL_EVENT_ERROR)
		die("status in event error");
	if (mask & WL_EVENT_HANGUP)
		wl_event_source_remove(status_event_source);

	n = read(fd, status, sizeof(status) - 1);
	if (n < 0 && errno != EWOULDBLOCK)
		die("read:");

	status[n] = '\0';
	status[strcspn(status, "\n")] = '\0';

	strncpy(stext, status, sizeof(stext));
	drawbars();

	return 0;
}

/* Touchpad swipe gestures -- see NOTES.md item 8. wlr_cursor rebroadcasts
 * every attached wlr_pointer's own swipe_begin/update/end events (same as
 * it already does for motion/button/axis), so these hang off `cursor`
 * itself rather than needing a per-device listener the way createpointer()
 * handles libinput config -- one set of listeners, wired once in setup(),
 * covers every touchpad. Pinch/hold aren't handled -- no config surface
 * asks for them yet, and wlr_cursor rebroadcasts those the same way if
 * ever wanted. */
void
swipebegin(struct wl_listener *listener, void *data)
{
	struct wlr_pointer_swipe_begin_event *event = data;

	gesture_dx = 0;
	gesture_dy = 0;
	gesture_fingers = event->fingers;
}

void
swipeupdate(struct wl_listener *listener, void *data)
{
	struct wlr_pointer_swipe_update_event *event = data;

	gesture_dx += event->dx;
	gesture_dy += event->dy;
}

/* Classifies the finished gesture by its dominant axis, then sign (matches
 * ashwc's own classify-on-end shape, see NOTES.md item 8), and dispatches
 * through the same wasp.keys action/arg machinery -- gestures[]/ngestures
 * are built by luaconfig.c's load_gestures() exactly like keys[]/nkeys are
 * for keybinding(). A cancelled gesture (compositor took over, e.g. an
 * edge-swipe some other protocol claimed) fires nothing. */
void
swipeend(struct wl_listener *listener, void *data)
{
	struct wlr_pointer_swipe_end_event *event = data;
	const char *direction;
	size_t gi;

	if (locked || event->cancelled)
		return;

	direction = fabs(gesture_dx) > fabs(gesture_dy)
		? (gesture_dx < 0 ? "left" : "right")
		: (gesture_dy < 0 ? "up" : "down");

	for (gi = 0; gi < ngestures; gi++) {
		const Gesture *g = &gestures[gi];
		if ((g->fingers == 0 || (uint32_t)g->fingers == gesture_fingers)
				&& g->direction && !strcmp(g->direction, direction)
				&& g->func) {
			g->func(&g->arg);
			return;
		}
	}
}

static void
setclienttags(Client *c, uint32_t newtags)
{
	Monitor *m = c->mon;

	c->tags = newtags;
	if (m == selmon)
		focusclient(focustop(m), 1);
	arrange(m);
	drawbars();
}

void
tag(const Arg *arg)
{
	Client *sel = focustop(selmon);
	if (!sel || (arg->ui & TAGMASK) == 0)
		return;

	setclienttags(sel, arg->ui & TAGMASK);
}

void
tagmon(const Arg *arg)
{
	Client *sel = focustop(selmon);
	if (sel)
		setmon(sel, dirtomon(arg->i), 0);
}

int
tile(Monitor *m, uint32_t mask, PlaceClient place, void *data)
{
	unsigned int mw, my, ty;
	int i, n = 0;
	Client *c;
	struct wlr_box area;

	wl_list_for_each(c, &clients, link)
		if ((c->mon == m && (c->tags & mask)) && !c->isfloating && !c->isfullscreen)
			n++;
	if (n == 0)
		return 0;
	area = gappedarea(m, n);

	if (n > m->nmaster)
		mw = m->nmaster ? (int)roundf(area.width * m->mfact) : 0;
	else
		mw = area.width;
	i = my = ty = 0;
	wl_list_for_each(c, &clients, link) {
		struct wlr_box slot;
		if (!(c->mon == m && (c->tags & mask)) || c->isfloating || c->isfullscreen)
			continue;
		if (i < m->nmaster) {
			slot = (struct wlr_box){.x = area.x, .y = area.y + my, .width = mw,
				.height = (area.height - my) / (MIN(n, m->nmaster) - i)};
			place(c, insetgap(slot), data);
			my += slot.height;
		} else {
			slot = (struct wlr_box){.x = area.x + mw, .y = area.y + ty,
				.width = area.width - mw, .height = (area.height - ty) / (n - i)};
			place(c, insetgap(slot), data);
			ty += slot.height;
		}
		i++;
	}
	return n;
}

int
dwindle(Monitor *m, uint32_t mask, PlaceClient place, void *data)
{
	/* Adapted from dwl-patches' dwindle patch (fibonacci-spiral tiling:
	 * each successive window halves whatever space is left, alternating
	 * horizontal/vertical splits). Reachable from config.lua as the
	 * "dwindle"/"fibonacci" setlayout target -- see wasp_layout_by_name(). */
	unsigned int i, n = 0;
	int nx, ny, nw, nh;
	int horizontal;
	Client *c;
	struct wlr_box area;

	wl_list_for_each(c, &clients, link)
		if ((c->mon == m && (c->tags & mask)) && !c->isfloating && !c->isfullscreen)
			n++;
	if (n == 0)
		return 0;
	area = gappedarea(m, (int)n);

	nx = area.x;
	ny = area.y;
	nw = area.width;
	nh = area.height;
	horizontal = 1;
	i = 0;

	wl_list_for_each(c, &clients, link) {
		struct wlr_box slot;
		if (!(c->mon == m && (c->tags & mask)) || c->isfloating || c->isfullscreen)
			continue;

		if (i == n - 1) {
			slot = (struct wlr_box){nx, ny, nw, nh};
			place(c, insetgap(slot), data);
		} else if (horizontal) {
			int w = nw / 2;
			slot = (struct wlr_box){nx, ny, w, nh};
			place(c, insetgap(slot), data);
			nx += w;
			nw -= w;
		} else {
			int h = nh / 2;
			slot = (struct wlr_box){nx, ny, nw, h};
			place(c, insetgap(slot), data);
			ny += h;
			nh -= h;
		}

		horizontal = !horizontal;
		i++;
	}
	return n;
}

void
togglebar(const Arg *arg)
{
	wlr_scene_node_set_enabled(&selmon->scene_buffer->node,
		!selmon->scene_buffer->node.enabled);
	arrangelayers(selmon);
	drawbars();
}

void
togglefloating(const Arg *arg)
{
	Client *sel = focustop(selmon);
	/* return if fullscreen */
	if (sel && !sel->isfullscreen)
		setfloating(sel, !sel->isfloating);
}

void
togglefullscreen(const Arg *arg)
{
	Client *sel = focustop(selmon);
	if (sel)
		setfullscreen(sel, !sel->isfullscreen);
}

/* wasp: named scratchpads -- see Scratchpad in luaconfig.h and the
 * `scratchpad` field/SPTAG comment on Client. */
Scratchpad *
scratchpad_by_name(const char *name)
{
	size_t i;
	if (!name)
		return NULL;
	for (i = 0; i < nscratchpads; i++)
		if (!strcmp(scratchpads[i].name, name))
			return &scratchpads[i];
	return NULL;
}

struct wlr_box
scratchpadgeom(Monitor *m, Scratchpad *sp)
{
	/* sp->w/sp->h fraction of m's usable area, centered -- centeredgeom()
	 * (see applyrules(), which also uses it for the `center` rule field)
	 * does the actual centering math. */
	return centeredgeom(m, (int)(m->w.width * sp->w), (int)(m->w.height * sp->h));
}

void
togglescratchpad(const Arg *arg)
{
	/* arg->v is the slot's name (a string built by luaconfig.c's
	 * build_key_arg()) -- resolved against the live `scratchpads` array
	 * here, at call time, rather than cached, since that array is rebuilt
	 * from scratch on every config reload (see luaconfig.h).
	 *
	 * Hide/show reuses the ordinary VISIBLEON()/arrange() visibility
	 * machinery instead of touching scene-node enable state directly: a
	 * hidden scratchpad's tags is set to SPTAG (never part of any
	 * monitor's normal tagset), so arrange()'s usual per-client
	 * VISIBLEON() walk hides it for free, same as any other tag switch.
	 *
	 * "Currently visible right here" (VISIBLEON(found, selmon)) is the
	 * hide/show decision, not just "does it have SPTAG" -- so toggling a
	 * scratchpad that's floating-but-on-a-different-tag/monitor always
	 * brings it *here* first, rather than hiding it further, matching
	 * what a drop-down terminal is expected to do. */
	const char *name = arg && arg->v ? (const char *)arg->v : NULL;
	Scratchpad *sp = scratchpad_by_name(name);
	Client *c, *found = NULL;

	if (!sp || !selmon)
		return;

	wl_list_for_each(c, &clients, link) {
		if (c->scratchpad && !strcmp(c->scratchpad, name)) {
			found = c;
			break;
		}
	}

	if (!found) {
		/* Not running yet -- spawn it, mapnotify() claims and shows the
		 * client once it maps (matched by app_id). */
		pending_scratchpad_name = sp->name;
		pending_scratchpad_appid = sp->app_id;
		spawn(&(Arg){ .v = sp->cmd });
		return;
	}

	if (VISIBLEON(found, selmon)) {
		found->tags = SPTAG;
		arrange(selmon);
		focusclient(focustop(selmon), 1);
	} else {
		found->mon = selmon;
		found->tags = selmon->tagset[selmon->seltags];
		setfloating(found, 1); /* reparents scene node + arrange(selmon) + drawbars() */
		resize(found, scratchpadgeom(selmon, sp), 0);
		focusclient(found, 1);
	}
	drawbars();
}

void
moveresizekb(const Arg *arg)
{
	/* Adapted from dwl-patches' moveresizekb patch: nudge/resize the
	 * focused floating (or floating-layout) client by keyboard, no mouse
	 * grab needed. arg->v is a heap int[4] {dx, dy, dw, dh} built by
	 * luaconfig.c's build_key_arg() from a config.lua entry's
	 * dx/dy/dw/dh fields. */
	Client *c = focustop(selmon);
	Monitor *m = selmon;
	const int *d;
	Client *prev_grabc;

	if (!(m && arg && arg->v && c))
		return;
	if (!(c->isfloating || m->lt[m->sellt]->arrange == NULL))
		return;

	d = arg->v;
	/* wasp: briefly stand in as grabc -- start_animation() (wasp.animations,
	 * see NOTES.md item 3) treats "c == grabc" as "this is a real
	 * interactive move/resize, apply instantly" the same way movemouse's/
	 * resizemouse's own grabc-driven resize() calls already do; this one
	 * has no continuous grab of its own (a single keypress, not a drag)
	 * but is exactly as interactive in the sense that matters here.
	 * Restored right after -- see prev_grabc -- in case a real mouse grab
	 * happened to be in progress at the same time (unlikely, but cheap to
	 * not clobber). */
	prev_grabc = grabc;
	grabc = c;
	resize(c, (struct wlr_box){
		.x = c->geom.x + d[0],
		.y = c->geom.y + d[1],
		.width = c->geom.width + d[2],
		.height = c->geom.height + d[3],
	}, 1);
	grabc = prev_grabc;
}

void
toggletag(const Arg *arg)
{
	uint32_t newtags;
	Client *sel = focustop(selmon);
	if (!sel || !(newtags = sel->tags ^ (arg->ui & TAGMASK)))
		return;

	setclienttags(sel, newtags);
}

void
toggleview(const Arg *arg)
{
	uint32_t newtagset;
	if (!(newtagset = selmon ? selmon->tagset[selmon->seltags] ^ (arg->ui & TAGMASK) : 0))
		return;

	if (overview.mon == selmon)
		overview_dismiss();
	selmon->tagset[selmon->seltags] = newtagset;
	focusclient(focustop(selmon), 1);
	arrange(selmon);
	drawbars();
}

void
unlocksession(struct wl_listener *listener, void *data)
{
	SessionLock *lock = wl_container_of(listener, lock, unlock);
	destroylock(lock, 1);
}

void
unmaplayersurfacenotify(struct wl_listener *listener, void *data)
{
	LayerSurface *l = wl_container_of(listener, l, unmap);

	l->mapped = 0;
	wlr_scene_node_set_enabled(&l->scene->node, 0);
	if (l == exclusive_focus)
		exclusive_focus = NULL;
	if (l->layer_surface->output && (l->mon = l->layer_surface->output->data))
		arrangelayers(l->mon);
	if (l->layer_surface->surface == seat->keyboard_state.focused_surface)
		focusclient(focustop(selmon), 1);
	motionnotify(0, NULL, 0, 0, 0, 0);
}

void
unmapnotify(struct wl_listener *listener, void *data)
{
	/* Called when the surface is unmapped, and should no longer be shown. */
	Client *c = wl_container_of(listener, c, unmap);
	if (overview.pressed == c) {
		overview_clear_press();
		overview_motion();
	}
	if (c == grabc) {
		cursor_mode = CurNormal;
		grabc = NULL;
	}
	if (c == focused_client)
		focused_client = NULL;

	if (client_is_unmanaged(c)) {
		if (c == exclusive_focus) {
			exclusive_focus = NULL;
			focusclient(focustop(selmon), 1);
		}
	} else {
		/* wasp: snapshot before setmon(c, NULL, 0) below wipes c->mon --
		 * init_closing_client() needs it (and c->geom/c->scene, all still
		 * live at this point) to know where/whether to animate a close.
		 * wasp.animations, see NOTES.md item 3. */
		init_closing_client(c);
		wl_list_remove(&c->link);
		setmon(c, NULL, 0);
		wl_list_remove(&c->flink);

		/* wasp: modern screen-capture protocol (NOTES.md item 9).
		 * capture_source's own lifetime is tied to capture_scene's root
		 * node per wlr_ext_image_capture_source_v1_create_with_scene_node()'s
		 * own contract (its events.destroy fires off that node going
		 * away), so destroying capture_scene alone is enough -- no
		 * separate call needed even if a capture_source was ever lazily
		 * created for this client. All three pointers are cleared since
		 * the Client outlives the unmap: updatetitle() still fires while
		 * unmapped, and a remap would otherwise hand the next capture
		 * request the freed capture_source. */
		if (c->ext_toplevel)
			wlr_ext_foreign_toplevel_handle_v1_destroy(c->ext_toplevel);
		if (c->capture_scene)
			wlr_scene_node_destroy(&c->capture_scene->tree.node);
		c->ext_toplevel = NULL;
		c->capture_scene = NULL;
		c->capture_source = NULL;
	}

	wlr_scene_node_destroy(&c->scene->node);
	client_surface(c)->data = NULL;
	drawbars();
	motionnotify(0, NULL, 0, 0, 0, 0);
}

void
updatemons(struct wl_listener *listener, void *data)
{
	/*
	 * Called whenever the output layout changes: adding or removing a
	 * monitor, changing an output's mode or position, etc. This is where
	 * the change officially happens and we update geometry, window
	 * positions, focus, and the stored configuration in wlroots'
	 * output-manager implementation.
	 */
	struct wlr_output_configuration_v1 *config
			= wlr_output_configuration_v1_create();
	Client *c;
	struct wlr_output_configuration_head_v1 *config_head;
	Monitor *m;

	/* First remove from the layout the disabled monitors */
	wl_list_for_each(m, &mons, link) {
		if (m->wlr_output->enabled)
			continue;
		if (overview.mon == m)
			overview_dismiss();
		config_head = wlr_output_configuration_head_v1_create(config, m->wlr_output);
		config_head->state.enabled = 0;
		if (m->asleep)
			continue;

		/* Remove this output from the layout to avoid cursor enter inside it */
		wlr_output_layout_remove(output_layout, m->wlr_output);
		closemon(m);
		m->m = m->w = (struct wlr_box){0};
	}
	/* Insert outputs that need to */
	wl_list_for_each(m, &mons, link) {
		if (m->wlr_output->enabled
				&& !wlr_output_layout_get(output_layout, m->wlr_output))
			wlr_output_layout_add_auto(output_layout, m->wlr_output);
	}

	/* Now that we update the output layout we can get its box */
	wlr_output_layout_get_box(output_layout, NULL, &sgeom);

	wlr_scene_node_set_position(&root_bg->node, sgeom.x, sgeom.y);
	wlr_scene_rect_set_size(root_bg, sgeom.width, sgeom.height);

	/* Make sure the clients are hidden when dwl is locked */
	wlr_scene_node_set_position(&locked_bg->node, sgeom.x, sgeom.y);
	wlr_scene_rect_set_size(locked_bg, sgeom.width, sgeom.height);

	wl_list_for_each(m, &mons, link) {
		if (!m->wlr_output->enabled)
			continue;
		config_head = wlr_output_configuration_head_v1_create(config, m->wlr_output);

		/* Get the effective monitor geometry to use for surfaces */
		wlr_output_layout_get_box(output_layout, m->wlr_output, &m->m);
		m->w = m->m;
		wlr_scene_output_set_position(m->scene_output, m->m.x, m->m.y);

		wlr_scene_node_set_position(&m->fullscreen_bg->node, m->m.x, m->m.y);
		wlr_scene_rect_set_size(m->fullscreen_bg, m->m.width, m->m.height);

		/* wasp: background blur (wasp.blur.enable, NOTES.md item 7) --
		 * sized/positioned to exactly this output's own box, same
		 * pattern as fullscreen_bg right above. */
		if (m->blur) {
			wlr_scene_node_set_position(&m->blur->node, m->m.x, m->m.y);
			wlr_scene_optimized_blur_set_size(m->blur, m->m.width, m->m.height);
		}

		if (m->lock_surface) {
			struct wlr_scene_tree *scene_tree = m->lock_surface->surface->data;
			wlr_scene_node_set_position(&scene_tree->node, m->m.x, m->m.y);
			wlr_session_lock_surface_v1_configure(m->lock_surface, m->m.width, m->m.height);
		}

		/* Calculate the effective monitor geometry to use for clients */
		arrangelayers(m);
		/* Don't move clients to the left output when plugging monitors */
		arrange(m);
		/* make sure fullscreen clients have the right size */
		if ((c = focustop(m)) && c->isfullscreen)
			resize(c, m->m, 0);

		/* Try to re-set the gamma LUT when updating monitors,
		 * it's only really needed when enabling a disabled output, but meh. */
		m->gamma_lut_changed = 1;

		config_head->state.x = m->m.x;
		config_head->state.y = m->m.y;

		if (!selmon) {
			selmon = m;
		}
	}

	if (selmon && selmon->wlr_output->enabled) {
		wl_list_for_each(c, &clients, link) {
			if (!c->mon && client_surface(c)->mapped)
				setmon(c, selmon, c->tags);
		}
		focusclient(focustop(selmon), 1);
		if (selmon->lock_surface) {
			client_notify_enter(selmon->lock_surface->surface,
					wlr_seat_get_keyboard(seat));
			client_activate_surface(selmon->lock_surface->surface, 1);
		}
	}

	if (stext[0] == '\0')
		strncpy(stext, "wasp-"VERSION, sizeof(stext));
	wl_list_for_each(m, &mons, link) {
		updatebar(m);
		drawbar(m);
	}

	/* FIXME: figure out why the cursor image is at 0,0 after turning all
	 * the monitors on.
	 * Move the cursor image where it used to be. It does not generate a
	 * wl_pointer.motion event for the clients, it's only the image what it's
	 * at the wrong position after all. */
	wlr_cursor_move(cursor, NULL, 0, 0);

	wlr_output_manager_v1_set_configuration(output_mgr, config);
}

void
updatebar(Monitor *m)
{
	size_t i;
	int rw, rh;
	char fontattrs[12];

	wlr_output_transformed_resolution(m->wlr_output, &rw, &rh);
	m->b.width = rw;
	m->b.real_width = (int)((float)m->b.width / m->wlr_output->scale);

	wlr_scene_node_set_enabled(&m->scene_buffer->node, m->wlr_output->enabled ? showbar : 0);

	for (i = 0; i < LENGTH(m->pool); i++)
		if (m->pool[i]) {
			wlr_buffer_drop(&m->pool[i]->base);
			m->pool[i] = NULL;
		}

	if (m->b.scale == m->wlr_output->scale && m->drw)
		return;

	drwl_font_destroy(m->drw->font);
	snprintf(fontattrs, sizeof(fontattrs), "dpi=%.2f", 96. * m->wlr_output->scale);
	if (!(drwl_font_create(m->drw, LENGTH(fonts), fonts, fontattrs)))
		die("Could not load font");

	m->b.scale = m->wlr_output->scale;
	m->lrpad = m->drw->font->height;
	m->b.height = m->drw->font->height + 2;
	m->b.real_height = (int)((float)m->b.height / m->wlr_output->scale);
}

void
updatetitle(struct wl_listener *listener, void *data)
{
	Client *c = wl_container_of(listener, c, set_title);
	if (c == focustop(c->mon))
		drawbars();
	/* wasp: keep the foreign-toplevel handle's title in sync (NOTES.md
	 * item 9) -- app_id isn't tracked here since dwl/wasp never listen
	 * for it changing post-map at all, matching upstream's own scope;
	 * title is the only field that can actually change on this path. */
	if (c->ext_toplevel)
		wlr_ext_foreign_toplevel_handle_v1_update_state(c->ext_toplevel,
				&(struct wlr_ext_foreign_toplevel_handle_v1_state){
					.app_id = client_get_appid(c),
					.title = client_get_title(c),
				});
}

void
urgent(struct wl_listener *listener, void *data)
{
	struct wlr_xdg_activation_v1_request_activate_event *event = data;
	Client *c = NULL;
	toplevel_from_wlr_surface(event->surface, &c, NULL);
	if (!c || c == focustop(selmon))
		return;

	c->isurgent = 1;
	drawbars();

	if (client_surface(c)->mapped)
		client_set_border_color(c, (float[])COLOR(colors[SchemeUrg][ColBorder]));
}

void
view(const Arg *arg)
{
	if (!selmon || (arg->ui & TAGMASK) == selmon->tagset[selmon->seltags])
		return;
	if (overview.mon == selmon)
		overview_dismiss();
	selmon->seltags ^= 1; /* toggle sel tagset */
	if (arg->ui & TAGMASK)
		selmon->tagset[selmon->seltags] = arg->ui & TAGMASK;
	focusclient(focustop(selmon), 1);
	arrange(selmon);
	drawbars();
}

/* wasp: "next/previous workspace", e.g. for a 4-finger swipe gesture --
 * dwm-style tags are a bitmask, not a linear index, so there's no
 * inherent "next" tag. Treats the *lowest* bit currently set as "the"
 * active tag (the common case is exactly one bit set -- with several,
 * or none, this just picks a deterministic starting point rather than
 * refusing to shift), wraps by arg->i (+1/-1) through LENGTH(tags), and
 * hands the result to view() so Mod+Tab's "go back" bookkeeping (the
 * seltags toggle) stays consistent afterward. No-op if selmon is unset
 * or arg->i is 0. */
void
viewshift(const Arg *arg)
{
	Arg a;
	unsigned int cur;
	int idx, n = LENGTH(tags);

	if (!selmon || !arg->i)
		return;
	cur = selmon->tagset[selmon->seltags] & TAGMASK;
	for (idx = 0; idx < n && !(cur & (1u << idx)); idx++)
		;
	if (idx == n)
		idx = 0;
	idx = ((idx + arg->i) % n + n) % n;
	a.ui = 1u << idx;
	view(&a);
}

void
virtualkeyboard(struct wl_listener *listener, void *data)
{
	struct wlr_virtual_keyboard_v1 *kb = data;
	/* virtual keyboards shouldn't share keyboard group */
	KeyboardGroup *group = createkeyboardgroup();
	/* Set the keymap to match the group keymap */
	wlr_keyboard_set_keymap(&kb->keyboard, group->wlr_group->keyboard.keymap);
	LISTEN(&kb->keyboard.base.events.destroy, &group->destroy, destroykeyboardgroup);

	/* Add the new keyboard to the group */
	wlr_keyboard_group_add_keyboard(group->wlr_group, &kb->keyboard);
	wlr_seat_set_capabilities(seat, seat->capabilities | WL_SEAT_CAPABILITY_KEYBOARD);
}

void
virtualpointer(struct wl_listener *listener, void *data)
{
	struct wlr_virtual_pointer_v1_new_pointer_event *event = data;
	struct wlr_input_device *device = &event->new_pointer->pointer.base;

	wlr_cursor_attach_input_device(cursor, device);
	if (event->suggested_output)
		wlr_cursor_map_input_to_output(cursor, device, event->suggested_output);
	wlr_seat_set_capabilities(seat, seat->capabilities | WL_SEAT_CAPABILITY_POINTER);
}

Monitor *
xytomon(double x, double y)
{
	struct wlr_output *o = wlr_output_layout_output_at(output_layout, x, y);
	return o ? o->data : NULL;
}

void
xytonode(double x, double y, struct wlr_surface **psurface,
		Client **pc, LayerSurface **pl, double *nx, double *ny)
{
	struct wlr_scene_node *node, *pnode;
	struct wlr_surface *surface = NULL;
	struct wlr_scene_surface *scene_surface = NULL;
	Client *c = NULL;
	LayerSurface *l = NULL;
	int layer;

	for (layer = NUM_LAYERS - 1; !surface && layer >= (locked ? LyrBlock : 0); layer--) {
		if (layer == LyrOverview)
			continue;
		if (!(node = wlr_scene_node_at(&layers[layer]->node, x, y, nx, ny)))
			continue;

		if (node->type == WLR_SCENE_NODE_BUFFER) {
			scene_surface = wlr_scene_surface_try_from_buffer(
					wlr_scene_buffer_from_node(node));
			if (!scene_surface) continue;
			surface = scene_surface->surface;
		}
		/* Walk the tree to find a node that knows the client */
		for (pnode = node; pnode && !c; pnode = &pnode->parent->node)
			c = pnode->data;
		if (c && c->type == LayerShell) {
			c = NULL;
			l = pnode->data;
		}
	}

	if (psurface) *psurface = surface;
	if (pc) *pc = c;
	if (pl) *pl = l;
}

void
zoom(const Arg *arg)
{
	Client *c, *sel = focustop(selmon);

	if (!sel || !selmon || !selmon->lt[selmon->sellt]->arrange || sel->isfloating)
		return;

	/* Search for the first tiled window that is not sel, marking sel as
	 * NULL if we pass it along the way */
	wl_list_for_each(c, &clients, link) {
		if (VISIBLEON(c, selmon) && !c->isfloating) {
			if (c != sel)
				break;
			sel = NULL;
		}
	}

	/* Return if no other tiled window was found */
	if (&c->link == &clients)
		return;

	/* If we passed sel, move c to the front; otherwise, move sel to the
	 * front */
	if (!sel)
		sel = c;
	wl_list_remove(&sel->link);
	wl_list_insert(&clients, &sel->link);

	focusclient(sel, 1);
	arrange(selmon);
}

#ifdef XWAYLAND
void
activatex11(struct wl_listener *listener, void *data)
{
	Client *c = wl_container_of(listener, c, activate);

	/* Only "managed" windows can be activated */
	if (!client_is_unmanaged(c))
		wlr_xwayland_surface_activate(c->surface.xwayland, 1);
}

void
associatex11(struct wl_listener *listener, void *data)
{
	Client *c = wl_container_of(listener, c, associate);

	LISTEN(&client_surface(c)->events.map, &c->map, mapnotify);
	LISTEN(&client_surface(c)->events.unmap, &c->unmap, unmapnotify);
}

void
configurex11(struct wl_listener *listener, void *data)
{
	Client *c = wl_container_of(listener, c, configure);
	struct wlr_xwayland_surface_configure_event *event = data;
	if (!client_surface(c) || !client_surface(c)->mapped
			|| client_is_unmanaged(c)) {
		wlr_xwayland_surface_configure(c->surface.xwayland,
				event->x, event->y, event->width, event->height);
		return;
	}
	if ((c->isfloating && c != grabc) || !c->mon->lt[c->mon->sellt]->arrange) {
		resize(c, (struct wlr_box){.x = event->x - c->bw,
				.y = event->y - c->bw, .width = event->width + c->bw * 2,
				.height = event->height + c->bw * 2}, 0);
	} else {
		arrange(c->mon);
	}
}

void
createnotifyx11(struct wl_listener *listener, void *data)
{
	struct wlr_xwayland_surface *xsurface = data;
	Client *c;

	/* Allocate a Client for this surface */
	c = xsurface->data = ecalloc(1, sizeof(*c));
	c->surface.xwayland = xsurface;
	c->type = X11;
	c->bw = client_is_unmanaged(c) ? 0 : borderpx;

	/* Listen to the various events it can emit */
	LISTEN(&xsurface->events.associate, &c->associate, associatex11);
	LISTEN(&xsurface->events.destroy, &c->destroy, destroynotify);
	LISTEN(&xsurface->events.dissociate, &c->dissociate, dissociatex11);
	LISTEN(&xsurface->events.request_activate, &c->activate, activatex11);
	LISTEN(&xsurface->events.request_configure, &c->configure, configurex11);
	LISTEN(&xsurface->events.request_fullscreen, &c->fullscreen, fullscreennotify);
	LISTEN(&xsurface->events.set_geometry, &c->set_geometry, setgeometryx11);
	LISTEN(&xsurface->events.set_hints, &c->set_hints, sethints);
	LISTEN(&xsurface->events.set_title, &c->set_title, updatetitle);
}

void
dissociatex11(struct wl_listener *listener, void *data)
{
	Client *c = wl_container_of(listener, c, dissociate);
	wl_list_remove(&c->map.link);
	wl_list_remove(&c->unmap.link);
}

void
setgeometryx11(struct wl_listener *listener, void *data)
{
	Client *c = wl_container_of(listener, c, set_geometry);

	if (!client_is_unmanaged(c) || !client_surface(c)
			|| !client_surface(c)->mapped)
		return;

	client_get_geometry(c, &c->geom);
	wlr_scene_node_set_position(&c->scene->node, c->geom.x, c->geom.y);
}

void
sethints(struct wl_listener *listener, void *data)
{
	Client *c = wl_container_of(listener, c, set_hints);
	struct wlr_surface *surface = client_surface(c);
	if (c == focustop(selmon) || !c->surface.xwayland->hints)
		return;

	c->isurgent = xcb_icccm_wm_hints_get_urgency(c->surface.xwayland->hints);
	drawbars();

	if (c->isurgent && surface && surface->mapped)
		client_set_border_color(c, (float[])COLOR(colors[SchemeUrg][ColBorder]));
}

void
xwaylandready(struct wl_listener *listener, void *data)
{
	struct wlr_xcursor *xcursor;

	/* assign the one and only seat */
	wlr_xwayland_set_seat(xwayland, seat);

	/* Set the default XWayland cursor to match the rest of dwl. */
	if ((xcursor = wlr_xcursor_manager_get_xcursor(cursor_mgr, "default", 1)))
		wlr_xwayland_set_cursor(xwayland, wlr_xcursor_image_get_buffer(xcursor->images[0]),
				xcursor->images[0]->hotspot_x, xcursor->images[0]->hotspot_y);
}
#endif

int
main(int argc, char *argv[])
{
	char *startup_cmd = NULL;
	int c;

	while ((c = getopt(argc, argv, "s:hdv")) != -1) {
		if (c == 's')
			startup_cmd = optarg;
		else if (c == 'd')
			log_level = WLR_DEBUG;
		else if (c == 'v')
			die("wasp " VERSION);
		else
			goto usage;
	}
	if (optind < argc)
		goto usage;

	/* Wayland requires XDG_RUNTIME_DIR for creating its communications socket */
	if (!getenv("XDG_RUNTIME_DIR"))
		die("XDG_RUNTIME_DIR must be set");
	waspconfig_load();
	setup();
	run(startup_cmd);
	cleanup();
	return EXIT_SUCCESS;

usage:
	die("Usage: %s [-v] [-d] [-s startup command]", argv[0]);
}
