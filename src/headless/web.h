/* web.h — ionospotter's web page (libsoup 3, on the main loop).
 *
 * The page itself is static (web/: HTML, JS, CSS built in as a GResource)
 * and draws in the browser from JSON:
 *
 *   GET  /, /app.js, /app.css   the page
 *   GET  /status.json           the status snapshot (skimmer-compare reads it)
 *   GET  /stats.json            history (?hours=N, default 24; &end=<unix s>: a
 *                               window ending then instead of now)
 *   GET  /api/log               the last log lines
 *   GET  /api/config            the config: the ini, what may be edited, backups
 *   GET  /api/spots             the spots the feed sent (?minutes=N, default 30, ≤ 120)
 *   GET  /api/wspr              the WSPR stations heard in the last 24 h (wspr.h)
 *   GET  /api/ft8               the FT8/FT4 decodes of the last 15 min (?dial=Hz: one
 *                               dial; &since=<unix ms>: newer only — ft8.h)
 *   GET  /api/js8               the JS8 frames of the last 15 min (?dial=Hz, &since=
 *                               as /api/ft8 — js8.h)
 *   GET  /api/jtty              the JTTY messages of the last 15 min (?dial=, &since= — jtty.h)
 *   GET  /api/voacap            the VOACAP prediction: ?band=&hour= the map's layer, ?p= a DXCC's
 *                               day (voacap.h)
 *   GET  /api/spotters          the skimmer instances on the LAN (a 0.8 s search)
 *   GET  /api/update            the updates: running, latest, staged, kept (settings_from)
 *   POST /api/config            a new config (settings_from only)
 *   POST /api/config/import    an exported ini (ini=…) as the config (settings_from)
 *   POST /api/restart           restart with the config on disk (settings_from)
 *   POST /api/rollback          the previous config back, restart (settings_from)
 *   POST /api/deepcw            fetch the DeepCW model (settings_from)
 *   POST /api/v4bench           CW v4's compute check, measured again (settings_from)
 *   POST /api/update            action=check | install | rollback (settings_from; update.h)
 *   GET  /api/phase?band=[&hz=] a phased band's line: one value a channel (gain where a
 *                               station is — `meas` says where it is measured on the
 *                               keying —, the floor drop, D_max; 0.25 dB steps, -128
 *                               none), the band's measured summary (`sum`), the watchdog;
 *                               hz=: that channel for the panel (`chan`)
 *   GET  /api/phase_hist?band=&hours=&end=  a phased band's coarse waterfall of what
 *                               phasing gave (phase_hist.h), for Statistics;
 *                               ?verdict=1&hours=: every phased band's means over the
 *                               window instead (does phasing pay)
 *   POST /api/phase             band=, mode=auto|mvdr|mrc|fixed|a|b [, gain_db=,
 *                               phase_deg=]: a phased band's combiner, live, not saved
 *                               (settings_from; docs/PHASING.md)
 *   GET  /api/redpitaya         the Red Pitaya over SSH: key, board, job (settings_from;
 *                               rp_manage.h)
 *   POST /api/redpitaya         action=connect | probe | status | install | uninstall | sel
 *                               (settings_from; the password only on a first connect)
 *   GET  /api/visitor           {"login","need","call","free"}: must this client sign in
 *   POST /api/visitor           call=… signs in (a cookie), logout=1 signs out — open
 *                               to all, same origin only (visitors.h)
 *   GET  /api/visitors          the visitors' log (settings_from)
 *   POST /api/seat           leave=<id>: a window of the page closed, its seat free ([access])
 *   GET  /api/banner            {"text","own","v","max"}: the page's picture and its text
 *                               ([page] banner_text) — open to all, the sign-in shows it
 *   GET  /banner.img            the picture: the one uploaded, else the block diagram
 *   POST /api/banner            the picture as the body (PNG/JPEG/WebP/GIF, ≤ 4 MB;
 *                               ?remove=1 takes it away) (settings_from)
 *   WS   /ws/waterfall          a band's spectrum, live (waterfall.h); src=s|a|b: a
 *                               phased band as it is decoded, or one antenna alone —
 *                               that viewer's picture and sound only
 *
 * With visitors on (skim_hd_web_set_visitors), a client that is not free —
 * not a manager, and not from [visitors] free_from without a proxy — gets
 * the page itself but no data (/status.json, /stats.json, /api/spots, /api/wspr,
 * /api/ft8, /api/js8, the waterfall: 401 {"error":"login"}) until it signs in with a
 * callsign.
 *
 * Every body comes from the owner's hooks — this module only routes, checks
 * who may change things and answers. A POST is refused (403) unless the
 * client's address is in settings_from and its Origin, when sent, is this
 * very page (a page from elsewhere, open in a browser ON this machine, must
 * not be able to post to 127.0.0.1).
 *
 * Part of IonoSpotter. GPL-3.0-or-later.
 */
#pragma once

#include <gio/gio.h>
#include <libsoup/soup.h>

#include "manager.h"
#include "visitors.h"

G_BEGIN_DECLS

typedef struct _SkimHdWeb SkimHdWeb;

/* Who asks: a client from outside (not a manager, not from free_from
 * without a proxy — it sees no machine readings: the CPU load, IQ lost;
 * the temperature it does), one from the LAN, or a manager (may POST: its address is in
 * settings_from). */
typedef enum {
  SKIM_HD_WEB_PUBLIC,
  SKIM_HD_WEB_LOCAL,
  SKIM_HD_WEB_MANAGER,
} SkimHdWebWho;

/* A hook answers with a body and an HTTP status; *type is the content type
 * (static string; default application/json). A POST hook gets the form
 * fields of an application/x-www-form-urlencoded body (empty table for
 * none). */
typedef char *(*SkimHdWebGet)(GHashTable *query, SkimHdWebWho who, guint *status,
                              const char **type, gpointer user);
typedef char *(*SkimHdWebPost)(GHashTable *form, guint *status, gpointer user);

typedef struct {
  SkimHdWebGet  status, stats, log, config, spotters, spots, skimsrv, wspr, ft8, js8, jtty, update,
                redpitaya, phase, phase_hist, ppm, radios, goodcalls, voacap, speedtest;
  SkimHdWebPost config_post, config_import, restart, rollback, deepcw, update_post, v4bench,
                redpitaya_post, phase_post, ppm_post, goodcalls_post, speedtest_post;
  /* a WebSocket viewer of the waterfall (peer: its address, for the log;
   * visitor: its sign-in token, NULL for a free client); the hook takes its
   * own reference */
  void        (*waterfall)(SoupWebsocketConnection *conn, const char *peer, const char *visitor,
                           gpointer user);
  gpointer      user;
} SkimHdWebHooks;

/* Listen on port (all interfaces). settings_from: the networks that may
 * POST (NULL-terminated "a.b.c.d" / "a.b.c.d/n" / "::1" …). */
SkimHdWeb *skim_hd_web_new(guint16 port, const char *const *settings_from,
                           const SkimHdWebHooks *hooks, GError **error);
void       skim_hd_web_free(SkimHdWeb *w);

/* Visitors from outside sign in (v: the log, kept by the caller; NULL = no
 * sign-in, everyone gets the data). free_from: the networks that need not
 * (NULL-terminated) — and that see the machine readings (SkimHdWebWho);
 * never set, every client that is not a manager counts as from outside. */
void       skim_hd_web_set_visitors(SkimHdWeb *w, SkimHdVisitors *v, const char *const *free_from);
/* The page's picture: kept as <dir>/banner.img (NULL dir: none can be
 * uploaded), its text ([page] banner_text, NULL = none). */
void       skim_hd_web_set_banner(SkimHdWeb *w, const char *dir, const char *text);
/* The link (docs/LINK.md, [link]): the origins of the web applications the
 * page's link answers in the browser ("scheme://host[:port]" or "*";
 * NULL-terminated, NULL = none) and the application the page offers to
 * open (NULL = none; its origin counts as listed). They are what GET
 * /api/link says ({"origins":[…],"app":…} — for everyone: the bridge asks
 * before any sign-in, and the list is what link.html's own header shows),
 * and the ONLY pages that may frame /link.html (its frame-ancestors; every
 * other answer stays unframable, the settings page above all). */
void       skim_hd_web_set_link(SkimHdWeb *w, const char *const *origins, const char *app);
/* The manager's password (manager.h): without one nobody may manage. The
 * caller keeps it and frees it after the web. */
void       skim_hd_web_set_manager(SkimHdWeb *w, SkimHdManager *m);

/* [access] (Dan, 2026-12-04): how many windows of the page clients from
 * outside (not a manager, not from free_from) may hold. A window is a seat:
 * the page sends its id (X-Sk-Seat, ?seat= on the waterfall's socket); a
 * seat lives while the page asks or its socket is open, and POST /api/seat
 * leave=<id> gives it back at once. per_ip: windows from one address (a
 * proxy's visitors by its word); users: in all; max_min: minutes a seat
 * lasts; busy_min: the minutes while the page is full and someone was
 * refused — the oldest seat over it goes first. 0 = no limit; all four 0 =
 * no seats kept. A refusal: 429 {"error":"seat","why":"ip"|"full"|"time",
 * and the four}; a socket closes with "seat:<why>". */
typedef struct {
  guint per_ip, users, max_min, busy_min;
} SkimHdWebAccess;
void       skim_hd_web_set_access(SkimHdWeb *w, const SkimHdWebAccess *a);
/* {"used","per_ip","users","max_min","busy_min","busy"} for status.json */
char      *skim_hd_web_access_json(SkimHdWeb *w);
/* The gate's hand: the seats' clock moved on by s seconds (then swept). */
void       skim_hd_web_access_skew(SkimHdWeb *w, gint64 s);

/* TRUE when addr (a client address) is inside one of nets. */
gboolean skim_hd_web_addr_allowed(const char *const *nets, GInetAddress *addr);

G_END_DECLS
