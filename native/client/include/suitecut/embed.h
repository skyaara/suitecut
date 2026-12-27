/* SPDX-License-Identifier: MIT */
/* Embedding SuiteCut: an app shows and drives tabs of a shared SuiteCut
 * session in its own window. The library speaks protocol 1 of
 * suitecut-session over its private Unix socket; it never runs an engine in
 * the app's process.
 *
 * Conventions are client.h's: every options struct starts with struct_size
 * and abi_version (SC_EMBED_ABI_VERSION here), handles are opaque, every
 * call returns sc_status and fills sc_error, close is idempotent, destroy
 * needs no call in flight on that handle, and the library never calls the
 * app back from its own threads. Every function may be called from any
 * thread and blocks for at most its timeout; starting a session is given at
 * least 60 s. client.h and SC_ABI_VERSION are unchanged.
 *
 * A struct may grow at its end between releases. The library then takes every
 * size it has had and reads only the fields the size covers. The init function
 * of a struct that has grown is a macro over NAME_init_sized, which is told the
 * size this header gives the struct and writes no further. The function of the
 * plain name, which an app built with an older header calls, writes only the
 * struct's first size; a binding that cannot use the macro, as Swift cannot,
 * calls NAME_init_sized with the size of its own struct. */
#ifndef SUITECUT_EMBED_H
#define SUITECUT_EMBED_H
#include "suitecut/client.h"
#ifdef __cplusplus
extern "C" {
#endif

#define SC_EMBED_ABI_VERSION 1u
/* Returned only by embed.h functions. A refusal's message starts with the
 * protocol's error code and a colon: "human_in_control: The person ...". */
#define SC_REFUSED ((sc_status)5)
#define SC_UNSUPPORTED ((sc_status)6)
#define SC_CLOSED ((sc_status)7)

typedef struct sc_session sc_session;
typedef struct sc_view sc_view;
typedef struct sc_event sc_event;
typedef struct sc_json sc_json; /* an owned UTF-8 JSON document */

SC_API uint32_t sc_embed_abi_version(void);
/* Copies the protocol code of an SC_REFUSED error, NUL-terminated, into
 * |code| and returns its length; 0 when the error is not a refusal. */
SC_API size_t sc_error_refusal(const sc_error* error, char* code, size_t code_size);
SC_API const char* sc_json_data(const sc_json* json, size_t* size);
SC_API void sc_json_destroy(sc_json* json);

/* ---- Runtime: find and check a runtime before using it. ----
 * |path| is a SuiteCut.app bundle (Contents/MacOS holds the programs) or a
 * directory holding suitecut-browser and suitecut-session. On macOS the
 * directory may be an embed kit, whose engine is
 * suitecut-browser.app/Contents/MacOS/suitecut-browser. On macOS a
 * signing requirement is checked against the whole bundle, nested code
 * included, before anything in it runs; for a directory, against both
 * programs and every .app and .framework at its top level. The service is then asked for its
 * version and protocols (suitecut-session --version --json); no engine
 * starts. A service too old to answer speaks protocol 0 only. */
typedef struct sc_runtime_options {
  size_t struct_size;
  uint32_t abi_version;
  const char* path; /* required */
  const char*
      signing_requirement; /* macOS code requirement; NULL skips the check (development only) */
  uint32_t protocol_min, protocol_max; /* what the app speaks; the defaults are 1 and 1 */
} sc_runtime_options;
typedef struct sc_runtime_info {
  size_t struct_size;
  uint32_t abi_version;
  char service_version[64];
  uint32_t protocol_min, protocol_max; /* what the service speaks */
  uint32_t protocol;                   /* the highest protocol both speak */
  uint32_t signature_verified;         /* 1 only when signing_requirement was checked and met */
  char engine_path[1024], service_path[1024];
} sc_runtime_info;
SC_API void sc_runtime_options_init(sc_runtime_options* options);
SC_API void sc_runtime_info_init(sc_runtime_info* info);
/* SC_UNSUPPORTED when the protocol ranges do not overlap; SC_ERROR when the
 * signature or the layout is wrong. */
SC_API sc_status sc_runtime_inspect(const sc_runtime_options* options, sc_runtime_info* out,
                                    sc_error* error);

/* ---- Session: start or join one as an owner. ---- */
typedef enum sc_session_role { SC_ROLE_HOST = 1, SC_ROLE_AGENT = 2 } sc_session_role;
#define SC_SESSION_START 1u /* start the service when it is not running */
/* This app answers the JavaScript dialogs on its owner's tabs: they arrive
 * as SC_EVENT_PROMPT_OPENED and wait for sc_prompt_answer_dialog. While no
 * connection of the owner sets it, the engine answers each dialog by default
 * (alerts and beforeunload accepted, confirm and prompt dismissed), as before.
 * A dialog nobody answers within the engine's 30 s is dismissed.
 *
 * A host (SC_ROLE_HOST) that sets it, with an engine that has host events
 * (the "prompts.person" capability), is also asked what only the person can
 * answer: file choosers, permission requests, HTTP logins, client
 * certificates, and where to save a download on a tab the agent does not
 * hold. These wait with no deadline of the session's, until answered, the
 * page drops them, or the last such host leaves; then the engine's policy
 * answers them as it did before. */
#define SC_SESSION_PROMPTS 2u
/* With SC_SESSION_START: the service this call starts also has the devtools
 * tool group, raw protocol access. No session has it by default. Its tools
 * (`devtools`, a DevTools protocol command; `submit`, `result` and `cancel`,
 * an engine command of any family) can do what the other groups gate (read
 * any cookie, HttpOnly ones included, read response bodies, intercept
 * requests) and can switch off the tracking the engine's waits rely on, so
 * it is for agents that debug a site the host trusts them with. Hosts of the
 * session have it; an agent gets it only from a grant that names "devtools",
 * never by joining without a grant. A grant gives the groups it names that
 * the session has; the agent's sc_session_describe lists what it got. Ignored
 * when the service is already running: its groups were fixed when it started. */
#define SC_SESSION_DEVTOOLS 4u
typedef struct sc_session_options {
  size_t struct_size;
  uint32_t abi_version;
  const sc_runtime_info* runtime; /* required with SC_SESSION_START */
  const char* name;               /* session name: letters, digits, '.', '_' and '-' */
  const char* directory;          /* absolute private directory for the session's socket. The socket
                                   * path, directory + "/" + name + ".sock", must fit AF_UNIX: at most
                                   * 103 bytes on macOS and 107 on Linux, or SC_INVALID_ARGUMENT */
  const char* profile;            /* absolute; used only when starting */
  const char* owner;              /* letters, digits, '.', '_', ':' and '-' */
  sc_session_role role;           /* default SC_ROLE_HOST */
  const char* grant;              /* an agent's grant from its host; NULL when none */
  const char *client_name, *client_version;
  uint32_t scale;      /* frame pixels per CSS pixel when starting; 0 keeps the service default */
  uint32_t idle_ms;    /* idle time before the service stops, when starting; 0 keeps its default */
  uint32_t timeout_ms; /* per request; 0 means 30000 */
  uint32_t flags;
} sc_session_options;
SC_API void sc_session_options_init(sc_session_options* options);
SC_API sc_status sc_session_open(const sc_session_options* options, sc_session** out,
                                 sc_error* error);
/* The service's hello reply: protocol, service, runtime, engine pid, role,
 * tool groups and capabilities. */
SC_API sc_status sc_session_describe(sc_session* session, sc_json** out, sc_error* error);
/* Host role. A grant lets an agent join as this owner with the tool groups
 * in |tools_csv| ("core,debug"; NULL grants "core"); ttl_ms 0 never expires.
 * The token is NUL-terminated; 65 bytes hold it. */
SC_API sc_status sc_session_grant(sc_session* session, const char* tools_csv, uint32_t ttl_ms,
                                  char* token, size_t token_size, sc_error* error);
SC_API sc_status sc_session_revoke(sc_session* session, const char* token, sc_error* error);
/* Closes this handle's connections. shutdown != 0 first asks the service to
 * close every owner's tabs and stop (host role only). Idempotent; calls on a
 * closed session return SC_CLOSED, and so, at once, do sc_session_next_event
 * and sc_view_next_frame calls that were waiting. */
SC_API sc_status sc_session_close(sc_session* session, int shutdown, sc_error* error);
SC_API void sc_session_destroy(sc_session* session);

/* ---- Tabs: only this owner's are visible. ---- */
typedef enum sc_control {
  SC_CONTROL_UNCLAIMED = 0,
  SC_CONTROL_AGENT = 1,
  SC_CONTROL_HUMAN = 2
} sc_control;
typedef enum sc_history {
  SC_HISTORY_BACK = 1,
  SC_HISTORY_FORWARD = 2,
  SC_HISTORY_RELOAD = 3
} sc_history;
typedef struct sc_tab {
  size_t struct_size;
  uint32_t abi_version;
  int32_t page;
  sc_control control;
  uint64_t generation; /* grows each time control changes hands */
} sc_tab;
SC_API void sc_tab_init(sc_tab* tab);
/* {"tabs":[{page, control, generation, url, title}], "cursor"}. With host
 * events (capability "tab.loading"), each tab also has loading, canGoBack
 * and canGoForward, and a popup its opener's page as "opener". With the
 * capability "tab.popup", a popup also has "popup":{disposition, userGesture,
 * x, y, width, height}: how the page asked for it to open ("tab",
 * "backgroundTab", "popup" for a small window, "window"), whether a person's or
 * an agent's input opened it, and the place and size the page gave, in CSS
 * pixels, each only if it did. The tab has that size already. With the
 * capability "crash", a tab whose renderer died has "crashed":true
 * (navigating it recovers it; other calls on it are refused as
 * "page_crashed"); with "loadError", one whose last main-frame load failed
 * has "loadError":{code, name, url}, and for a refused certificate also
 * "origin", "certificate" (as sc_tab_certificate gives it) and "acceptable":
 * whether sc_tab_accept_certificate can accept it. */
SC_API sc_status sc_tab_list(sc_session* session, sc_json** out, sc_error* error);
/* |url| NULL opens a blank tab. A host's tab opens unclaimed unless
 * for_agent != 0; an agent's opens held by the agent. */
SC_API sc_status sc_tab_open(sc_session* session, const char* url, int for_agent, sc_tab* out,
                             sc_error* error);
SC_API sc_status sc_tab_close(sc_session* session, int32_t page, sc_error* error);
/* Host role. Navigating takes the tab for the person. */
SC_API sc_status sc_tab_navigate(sc_session* session, int32_t page, const char* url, sc_tab* out,
                                 sc_error* error);
SC_API sc_status sc_tab_history(sc_session* session, int32_t page, sc_history step, sc_tab* out,
                                sc_error* error);
SC_API sc_status sc_tab_take(sc_session* session, int32_t page, sc_tab* out, sc_error* error);
SC_API sc_status sc_tab_release(sc_session* session, int32_t page, sc_tab* out, sc_error* error);
/* Host role. Stops the tab's load and, as navigating does, takes the tab
 * for the person. SC_UNSUPPORTED unless the session has host events
 * (capability "tabs.stop"). */
SC_API sc_status sc_tab_stop(sc_session* session, int32_t page, sc_tab* out, sc_error* error);
/* What an app may choose for one sleep. SC_SLEEP_DEFAULT leaves a time to the
 * engine, whose own is Chrome's where Chrome has one. What a person typed,
 * sends or plays, or has a camera, a call or a device open for, always keeps a
 * tab awake. */
#define SC_SLEEP_DEFAULT 0xFFFFFFFFu
#define SC_SLEEP_IGNORE_CHANGES 1u       /* a title or icon that changed while nobody saw it */
#define SC_SLEEP_IGNORE_NOTIFICATIONS 2u /* that the page may show notifications */
#define SC_SLEEP_IGNORE_PDF 4u           /* that the tab shows a PDF */
#define SC_SLEEP_IGNORE_PAUSED 8u        /* a sound or video paused part way */
typedef struct sc_sleep_options {
  size_t struct_size;
  uint32_t abi_version;
  uint32_t sound_ms;  /* how long after a sound the tab stays awake */
  uint32_t answer_ms; /* how long it waits for more of an answer that began */
  uint32_t settle_ms; /* how long after its load a page may still set its title and icon */
  uint32_t leave_ms;  /* how long its pagehide handlers may take; 0 does not run them */
  uint32_t wake_ms;   /* how long a call or screenshot that wakes it waits for its load */
  uint32_t ignore;    /* SC_SLEEP_IGNORE_* bits; 0 */
} sc_sleep_options;
SC_API void sc_sleep_options_init(sc_sleep_options* options);
/* Host role. Ends the renderer of a tab no view shows, to give its memory
 * back, and keeps the tab with its history. What needs the page next (a view,
 * a navigation, an agent's call, a screenshot) loads it again. SC_REFUSED
 * ("busy", and why) while anything in the tab would be lost: it plays, holds a
 * camera, was typed in, or can't be told. A tab this library shows through an
 * input-only view is the host's to leave alone. With the capability
 * "tabs.sleep", which it needs (SC_UNSUPPORTED without), sc_tab_list's tabs
 * have "audible", "capturing", "edited" and "sleeping". |options| may be NULL. */
SC_API sc_status sc_tab_sleep(sc_session* session, int32_t page, const sc_sleep_options* options,
                              sc_tab* out, sc_error* error);
/* Host role. muted != 0 silences a tab, 0 lets it sound again, wherever it goes
 * and whether or not it sleeps. It takes no tab and wakes none. With the
 * capability "tabs.mute", which it needs (SC_UNSUPPORTED without),
 * sc_tab_list's tabs have "muted". */
SC_API sc_status sc_tab_mute(sc_session* session, int32_t page, int muted, sc_tab* out,
                             sc_error* error);
/* Host role. The certificate the tab's document was loaded with: {"page",
 * "origin","certificate":{"subject":{"name","commonName","organization"},
 * "issuer":{the same},"validFrom","expires" (ms since 1970),"sha256" (hex),
 * "trusted"},"connection":{"protocol"}}. An http or internal page, and a
 * failed load, have null for both. SC_UNSUPPORTED without the capability
 * "tab.certificate". */
SC_API sc_status sc_tab_certificate(sc_session* session, int32_t page, sc_json** out,
                                    sc_error* error);
/* Host role. The person accepts the certificate this tab was just refused
 * for, as its loadError names it; load the page again afterwards. Only a
 * loopback server's (localhost, *.localhost, 127.0.0.0/8, ::1), for that
 * origin, certificate and profile, until the engine ends. Refused as
 * "not_acceptable" otherwise. */
SC_API sc_status sc_tab_accept_certificate(sc_session* session, int32_t page, const char* origin,
                                           const char* sha256, sc_error* error);
/* Writes a PNG of the tab to the absolute |path|. Does not take the tab. */
SC_API sc_status sc_tab_screenshot(sc_session* session, int32_t page, const char* path,
                                   sc_error* error);

/* ---- Views: a tab's frames, delivered to the app. ---- */
typedef enum sc_sink_kind {
  /* The library receives and checks the frames; read them with sc_view_next_frame. macOS. */
  SC_SINK_LIBRARY = 1,
  /* macOS: a bootstrap name the app checked a receive right in under itself,
   * receiving the frame messages directly. */
  SC_SINK_MACH_BOOTSTRAP = 2
} sc_sink_kind;
typedef struct sc_surface_sink {
  size_t struct_size;
  uint32_t abi_version;
  sc_sink_kind kind;
  const char* name; /* SC_SINK_MACH_BOOTSTRAP */
} sc_surface_sink;
typedef struct sc_view_options {
  size_t struct_size;
  uint32_t abi_version;
  int32_t page;
  const sc_surface_sink* sink; /* NULL: a view for input and resizing only, with no frames */
  int css_width, css_height;   /* both 0 keep the tab's size */
  int replace;                 /* take the tab's view over from another viewer */
  int reserved;                /* 0 */
  /* Added after the first release; a struct from an older header, without
   * it, is still taken. menus != 0: the page's context menus and <select>
   * popups come as SC_EVENT_VIEW_MENU for the app to show natively, answered
   * with sc_view_menu_answer, instead of no context menu at all and a select
   * popup drawn into the frames. SC_UNSUPPORTED without host events
   * (capability "view.menus"). */
  int menus;
} sc_view_options;
/* '420f': bi-planar Y'CbCr 4:2:0, full range, BT.601 */
#define SC_PIXEL_NV12_FULL_601 0x34323066u
typedef struct sc_frame {
  size_t struct_size;
  uint32_t abi_version;
  uint32_t width,
      height; /* device pixels: CSS size times the session's scale, rounded down to even */
  uint32_t pixel_format; /* SC_PIXEL_NV12_FULL_601 */
  uint64_t timestamp_us; /* the engine's mach_absolute_time, in microseconds */
  uint64_t received;     /* frames this view has received, the ones skipped for newer included */
  /* macOS: an IOSurfaceRef this frame owns, with its use count raised so the
   * engine does not draw into it, until sc_frame_release. To keep it longer,
   * CFRetain it and raise its use count yourself. */
  void* surface;
} sc_frame;
SC_API void sc_surface_sink_init(sc_surface_sink* sink);
SC_API void sc_view_options_init(sc_view_options* options);
SC_API void sc_view_options_init_sized(sc_view_options* options, size_t size);
#define sc_view_options_init(options) sc_view_options_init_sized((options), sizeof(sc_view_options))
SC_API void sc_frame_init(sc_frame* frame);
/* Host role. SC_UNSUPPORTED where the sink kind does not exist. */
SC_API sc_status sc_view_attach(sc_session* session, const sc_view_options* options, sc_view** out,
                                sc_error* error);
SC_API sc_status sc_view_resize(sc_view* view, int css_width, int css_height, sc_error* error);
/* The display a view is on, for what a page reads from window.screen,
 * window.screenX and an event's screenX, and to place and bound its popups.
 * Points with y down, as a page counts them, in any space of the app's as long
 * as every field uses the same one. */
typedef struct sc_screen {
  size_t struct_size;
  uint32_t abi_version;
  int x, y, width, height;                                         /* the whole display */
  int available_x, available_y, available_width, available_height; /* the part that is free of the
      menu bar, Dock or taskbar; all 0: all of it */
  int view_x, view_y;                                              /* the view's top left corner */
} sc_screen;
SC_API void sc_screen_init(sc_screen* screen);
/* The page has the display's size and place as its window.screen and its own as
 * screenX and screenY; Chromium gives it the whole display as the available
 * part too, and |available| bounds the popups it opens.
 * Without it, or with |screen| NULL, a page's screen is its view. Call it when
 * the view attaches and after its window moves, or changes displays; detaching
 * takes it back. A popup starts with its opener's. SC_UNSUPPORTED without the
 * capability "view.screen". */
SC_API sc_status sc_view_set_screen(sc_view* view, const sc_screen* screen, sc_error* error);
/* SC_SINK_LIBRARY only. Returns the newest frame; older waiting ones were
 * already released. SC_TIMEOUT when none arrived, and SC_CLOSED when none can
 * any more: the view was detached, the session handle closed or the engine
 * exited. A call that is waiting then returns at once. Frames from any process
 * other than the engine are discarded. */
SC_API sc_status sc_view_next_frame(sc_view* view, uint32_t wait_timeout_ms, sc_frame* out,
                                    sc_error* error);
SC_API void sc_frame_release(sc_frame* frame);
SC_API sc_status sc_view_detach(sc_view* view, sc_error* error);
SC_API void sc_view_destroy(sc_view* view);

/* ---- Input to a view's tab, in CSS pixels. ----
 * A press, a key or text takes the tab for the person; moving and
 * scrolling do not. A pointer or wheel event's modifiers are the keys the
 * app held down with sc_view_key ("Shift", "Control", "Alt", "Meta"),
 * unless the event names them in |modifiers| (from NSEvent.modifierFlags,
 * say). Naming them is better: a key whose key-up the app never saw (the
 * person switched apps with Cmd held) is then let go instead of turning
 * every later click into a Cmd-click. */
typedef enum sc_pointer_action {
  SC_POINTER_MOVE = 1,
  SC_POINTER_DOWN = 2,
  SC_POINTER_UP = 3,
  /* The pointer left the view (NSTrackingArea's mouseExited): hover ends
   * and the page gets mouseleave. SC_UNSUPPORTED without the capability
   * "input.pointer.leave". */
  SC_POINTER_LEAVE = 4
} sc_pointer_action;
#define SC_MODIFIER_SHIFT 1u
#define SC_MODIFIER_CONTROL 2u
#define SC_MODIFIER_ALT 4u
#define SC_MODIFIER_META 8u /* Command on macOS */
/* The keys sent with sc_view_key; what the init functions set. */
#define SC_MODIFIERS_FROM_KEYS 0xFFFFFFFFu
typedef enum sc_button { SC_BUTTON_LEFT = 1, SC_BUTTON_RIGHT = 2, SC_BUTTON_MIDDLE = 3 } sc_button;
typedef struct sc_pointer_event {
  size_t struct_size;
  uint32_t abi_version;
  sc_pointer_action action;
  double x, y;
  sc_button button;     /* down and up; default left */
  uint32_t click_count; /* down and up; default 1 */
  /* Added after the first release; a struct from an older header, without
   * it, is still taken. SC_MODIFIER_* bits held down, or
   * SC_MODIFIERS_FROM_KEYS. Sent only to a session with the capability
   * "input.modifiers"; an older one uses the keys. */
  uint32_t modifiers;
} sc_pointer_event;
/* Where a trackpad's scroll is in its gesture: NSEvent.phase and
 * NSEvent.momentumPhase. */
typedef enum sc_wheel_phase {
  SC_WHEEL_PHASE_NONE = 0,
  SC_WHEEL_PHASE_MAY_BEGIN = 1, /* phase only */
  SC_WHEEL_PHASE_BEGAN = 2,
  SC_WHEEL_PHASE_CHANGED = 3,
  SC_WHEEL_PHASE_ENDED = 4,
  SC_WHEEL_PHASE_CANCELLED = 5 /* phase only */
} sc_wheel_phase;
typedef struct sc_wheel_event {
  size_t struct_size;
  uint32_t abi_version;
  double x, y, delta_x, delta_y;
  /* Added after the first release; a struct from an older header, without
   * them, is still taken. Sent only to a session with the capability
   * "input.wheel.phase" (precise, phase, momentum) or "input.modifiers". */
  int precise; /* a trackpad's pixel deltas: NSEvent.hasPreciseScrollingDeltas */
  sc_wheel_phase phase, momentum;
  uint32_t modifiers; /* as a pointer event's */
} sc_wheel_event;
typedef struct sc_key_event {
  size_t struct_size;
  uint32_t abi_version;
  int down;        /* 1 pressed, 0 released */
  const char* key; /* a DOM key value: "Enter", "ArrowLeft", "Shift", "a" */
} sc_key_event;
SC_API void sc_pointer_event_init(sc_pointer_event* event);
SC_API void sc_pointer_event_init_sized(sc_pointer_event* event, size_t size);
#define sc_pointer_event_init(event) sc_pointer_event_init_sized((event), sizeof(sc_pointer_event))
SC_API void sc_wheel_event_init(sc_wheel_event* event);
SC_API void sc_wheel_event_init_sized(sc_wheel_event* event, size_t size);
#define sc_wheel_event_init(event) sc_wheel_event_init_sized((event), sizeof(sc_wheel_event))
SC_API void sc_key_event_init(sc_key_event* event);
/* Moves sent while another input of this view is on its way are coalesced:
 * only the newest waiting move is sent. */
SC_API sc_status sc_view_pointer(sc_view* view, const sc_pointer_event* event, sc_error* error);
SC_API sc_status sc_view_wheel(sc_view* view, const sc_wheel_event* event, sc_error* error);
SC_API sc_status sc_view_key(sc_view* view, const sc_key_event* event, sc_error* error);
/* Inserts typed text at the focus. */
SC_API sc_status sc_view_text(sc_view* view, const char* utf8, size_t size, sc_error* error);

/* ---- Text input methods and edit commands ----
 * SC_UNSUPPORTED unless the session has host events (capabilities
 * "input.ime" and "input.edit"). They go in order with the view's other
 * input. Ranges count UTF-16 code units. SC_EVENT_VIEW_IME says where the
 * composition is drawn, for placing the input method's candidate window. */
typedef struct sc_ime_composition {
  size_t struct_size;
  uint32_t abi_version;
  const char* text; /* UTF-8 */
  size_t size;
  int32_t selection_start, selection_end; /* within the composition; -1 puts the caret at its end */
  int32_t replace_start, replace_end;     /* existing text the composition replaces; -1 for none */
} sc_ime_composition;
SC_API void sc_ime_composition_init(sc_ime_composition* composition);
/* Sets the marked text; takes the tab for the person. */
SC_API sc_status sc_view_ime_set(sc_view* view, const sc_ime_composition* composition,
                                 sc_error* error);
/* Commits |text| in place of the marked text (the selection is not used);
 * takes the tab for the person. */
SC_API sc_status sc_view_ime_commit(sc_view* view, const sc_ime_composition* composition,
                                    sc_error* error);
/* Drops the marked text. */
SC_API sc_status sc_view_ime_cancel(sc_view* view, sc_error* error);
typedef enum sc_edit_command {
  SC_EDIT_COPY = 1,
  SC_EDIT_CUT = 2,
  SC_EDIT_PASTE = 3,
  SC_EDIT_UNDO = 4,
  SC_EDIT_REDO = 5,
  SC_EDIT_SELECT_ALL = 6,
  SC_EDIT_DELETE = 7
} sc_edit_command;
/* On the focused frame, with the engine's clipboard. Every command but copy
 * takes the tab for the person. */
SC_API sc_status sc_view_edit(sc_view* view, sc_edit_command command, sc_error* error);

/* ---- Menus, find in page and zoom ---- */
/* Answers the SC_EVENT_VIEW_MENU |menu|: |item| is the chosen item's "id",
 * or -1 to dismiss it. A context menu's chosen command runs in the engine
 * (Copy, Paste, Select All...); a select's item is the option's index, and
 * choosing it fires input and change. Refused with menu_closed once the
 * menu was answered, replaced or closed. Needs a view attached with menus. */
SC_API sc_status sc_view_menu_answer(sc_view* view, int32_t menu, int32_t item, sc_error* error);
typedef enum sc_find_step {
  SC_FIND_START = 1, /* highlights every match of |text| and selects the first */
  SC_FIND_NEXT = 2,
  SC_FIND_PREVIOUS = 3,
  SC_FIND_STOP = 4 /* leaves the selection on the active match unless SC_FIND_CLEAR */
} sc_find_step;
#define SC_FIND_MATCH_CASE 1u /* start */
#define SC_FIND_BACKWARD 2u   /* start: select the last match first */
#define SC_FIND_CLEAR 4u      /* stop: clear the selection too */
/* Find in page (Cmd-F). Results come as SC_EVENT_VIEW_FIND, several per
 * search as matches are counted. |text| is for SC_FIND_START only.
 * SC_UNSUPPORTED without host events (capability "find"). */
SC_API sc_status sc_view_find(sc_view* view, sc_find_step step, const char* text, uint32_t flags,
                              sc_error* error);
typedef enum sc_zoom_command {
  SC_ZOOM_GET = 0,   /* only reads it */
  SC_ZOOM_IN = 1,    /* Chrome's next step up: Cmd-+ */
  SC_ZOOM_OUT = 2,   /* Cmd-- */
  SC_ZOOM_RESET = 3, /* Cmd-0 */
  SC_ZOOM_SET = 4    /* to |factor|, 0.25 to 5: a pinch, sent as it goes */
} sc_zoom_command;
/* Page zoom, which lays the page out again as Chrome's does; |factor_out|
 * (may be NULL) gets the zoom after it. SC_UNSUPPORTED without the
 * capability "view.zoom". */
SC_API sc_status sc_view_zoom(sc_view* view, sc_zoom_command command, double factor,
                              double* factor_out, sc_error* error);

/* ---- Prompts: dialogs a page opened, for the person or the agent ---- */
/* Answers the dialog |prompt| (its "id" from SC_EVENT_PROMPT_OPENED).
 * accept != 0 presses OK. |text| is a prompt dialog's answer; NULL keeps its
 * default value. A host answers any of its owner's prompts; an agent only
 * on a tab it holds. Refused with prompt_gone once it was answered or
 * closed. Answering does not take the tab. */
SC_API sc_status sc_prompt_answer_dialog(sc_session* session, const char* prompt, int accept,
                                         const char* text, sc_error* error);
/* A person's prompts, answered only by a host. Each is refused with
 * prompt_gone once answered or closed, and with invalid_path (naming the
 * path) or invalid_request when the answer does not fit the prompt. */
/* A "file" prompt: |count| absolute paths. Each must exist and be a readable
 * regular file, or a directory for mode "openFolder"; for mode "save", one
 * new or existing file in a writable directory. One path unless the mode is
 * "openMultiple". */
SC_API sc_status sc_prompt_answer_files(sc_session* session, const char* prompt,
                                        const char* const* paths, size_t count, sc_error* error);
/* A "permission" prompt: allow != 0 grants every permission it lists, for
 * this request only; nothing is remembered. */
SC_API sc_status sc_prompt_answer_permission(sc_session* session, const char* prompt, int allow,
                                             sc_error* error);
/* An "auth" prompt. The password goes to the engine and is not kept,
 * logged or echoed by the session. */
SC_API sc_status sc_prompt_answer_login(sc_session* session, const char* prompt,
                                        const char* username, const char* password,
                                        sc_error* error);
/* A "certificate" prompt: the "index" of one it lists. */
SC_API sc_status sc_prompt_answer_certificate(sc_session* session, const char* prompt,
                                              int32_t index, sc_error* error);
/* A "download" prompt: an absolute path in a writable directory. The prompt
 * closes once the download has completed and been saved there ("path"), or
 * with outcome "failed" and an "error". */
SC_API sc_status sc_prompt_answer_download(sc_session* session, const char* prompt,
                                           const char* path, sc_error* error);
/* Refuses any prompt: a dialog is dismissed, a chooser or login cancelled, a
 * permission denied, no certificate sent, a download cancelled. */
SC_API sc_status sc_prompt_cancel(sc_session* session, const char* prompt, sc_error* error);

/* ---- Agent calls ---- */
/* {"tools":[{name, description, inputSchema}]} for this connection's grant. */
SC_API sc_status sc_agent_catalog(sc_session* session, sc_json** out, sc_error* error);
/* Claims an unclaimed tab for the agent before the call. expect_generation
 * 0 skips the generation check; timeout_ms 0 uses the session's.
 * {"result", "generation", "controlLost"?} */
SC_API sc_status sc_agent_call(sc_session* session, int32_t page, const char* tool,
                               const char* arguments_json, size_t arguments_size,
                               uint64_t expect_generation, uint32_t timeout_ms, sc_json** out,
                               sc_error* error);

/* ---- Events for this owner, from the session's cursor ---- */
/* Kinds are added over time; treat any you do not know as SC_EVENT_OTHER. */
typedef enum sc_event_kind {
  SC_EVENT_OTHER = 0,         /* a kind this library does not name; read its JSON */
  SC_EVENT_TAB_CHANGED = 1,   /* {"tab":{...}} */
  SC_EVENT_TAB_CLOSED = 2,    /* {"page"} */
  SC_EVENT_RESYNC = 3,        /* events were missed: list the tabs again */
  SC_EVENT_ENGINE_EXITED = 4, /* the session's engine is gone; open the session again */
  /* With host events: */
  SC_EVENT_TAB_LOADING = 5, /* {"page","loading","progress" 0..1,"canGoBack","canGoForward"} */
  SC_EVENT_TAB_TITLE = 6,   /* {"page","title"}: the engine's title, which may be the URL */
  SC_EVENT_VIEW_CURSOR =
      7, /* {"view","cursor"}: a CSS cursor name; "custom" adds hotspotX/Y, width, height */
  SC_EVENT_VIEW_IME = 8, /* {"view","range":[from,to],"bounds":[[x,y,w,h],...]}: CSS pixels */
  /* To an owner one of whose connections set SC_SESSION_PROMPTS: */
  SC_EVENT_PROMPT_OPENED =
      9, /* {"prompt":{"id","page","kind":"dialog","dialog":"alert"|"confirm"|"prompt"|
          * "beforeunload","message","defaultValue","url","deadlineMs"}}; to a host
          * with prompts.person also "kind":
          * "file"
          * {"mode":"open"|"openMultiple"|"openFolder"|"save","title","defaultPath","accept"},
          * "permission" {"origin","permissions":[names]},
          * "auth" {"url","proxy","host","port","realm","scheme"},
          * "certificate" {"host","port","proxy","certificates":[{"index","subject","issuer",
          *   "validFrom","expires"}]} (ms since 1970),
          * "download" {"url","suggestedName","mimeType","totalBytes"?} */
  SC_EVENT_PROMPT_CLOSED =
      10, /* {"prompt","page","outcome":"accepted"|"dismissed"|"timeout"|"closed"|"failed",
           * "path"? (a saved download),"error"? (failed)} */
  /* To a view attached with menus: */
  SC_EVENT_VIEW_MENU = 11, /* {"view","menu","state":"opened","kind":"context"|"select","x","y",
                            * "width"?,"height"? (a select's rectangle),"items":[{"type":
                            * "command"|"check"|"radio"|"separator"|"submenu"|"header","id"?,
                            * "label"?,"enabled"?,"checked"?,"group"?,"items"? (submenu)}],
                            * "context"? {"editable","selection","link","source","media",
                            * "title","page","frame","misspelled"}}, or
                            * {"view","menu","state":"closed","reason"}: CSS pixels */
  /* With host events: */
  SC_EVENT_VIEW_FIND = 12,      /* {"view","text","matches","active" (1-based, 0 none),"final",
                                 * "rect":[x,y,width,height]} */
  SC_EVENT_TAB_CERTIFICATE = 13 /* what sc_tab_certificate gives, when it changes */
} sc_event_kind;
/* Long-polls; SC_TIMEOUT when nothing happened. The first event a session
 * returns is SC_EVENT_RESYNC. */
SC_API sc_status sc_session_next_event(sc_session* session, uint32_t wait_timeout_ms,
                                       sc_event** out, sc_error* error);
SC_API sc_event_kind sc_event_kind_of(const sc_event* event);
/* The event's page (a view event's view), or 0. */
SC_API int32_t sc_event_page(const sc_event* event);
SC_API const char* sc_event_json(const sc_event* event, size_t* size);
SC_API void sc_event_destroy(sc_event* event);

#ifdef __cplusplus
}
#endif
#endif
