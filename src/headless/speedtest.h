/* speedtest.h — this PC's connection measured with M-Lab's ndt7 (Settings →
 * Network → Access → Measure; Dan, 2026-12-04: "krátké měření rychlosti
 * připojení a na základě něj vyplň hodnoty max počtu uživatelů").
 *
 * Measurement Lab (measurementlab.net) runs ndt7 for any client: its locate
 * API names the nearest server, a WebSocket download (the server sends for
 * ~10 s) and upload (we send for 10 s, the server reports what it took in)
 * give the two speeds. The upload is what the page's visitors share. M-Lab
 * publishes every test as open data, this PC's IP address with it — the page
 * says so beside the button. Nothing of the station goes with it but
 * client_name=ionospotter and the version (M-Lab asks clients to name
 * themselves). One test at a time, its own thread; the last result is kept in
 * <state>/speedtest.json.
 * Part of IonoSpotter. GPL-3.0-or-later.
 */
#pragma once

#include <glib.h>

G_BEGIN_DECLS

typedef struct _SkimHdSpeedtest SkimHdSpeedtest;

/* state_dir: where speedtest.json is kept (NULL = not kept); locate_url NULL
 * = M-Lab's (the gate's stand-in otherwise, SKIM_NDT7_LOCATE). */
SkimHdSpeedtest *skim_hd_speedtest_new(const char *state_dir, const char *version, const char *locate_url);
void             skim_hd_speedtest_free(SkimHdSpeedtest *s);
/* FALSE while one runs. secs: each direction's length (2–15; 0 = 10). */
gboolean         skim_hd_speedtest_start(SkimHdSpeedtest *s, guint secs);
/* {"running", "phase" (locate|download|upload|done|error), "live" Mbit/s,
 *  "down", "up" Mbit/s (null none), "server", "t" (the result's time),
 *  "error"} */
char            *skim_hd_speedtest_json(SkimHdSpeedtest *s);

/* The parts, for the gate: the locate answer → the two URLs ("&" in
 * them read as "&"), the server's place; an ndt7 measurement (its TCPInfo,
 * else AppInfo) → bytes and µs. */
gboolean skim_hd_ndt7_locate_parse(const char *json, char **down, char **up, char **where);
gboolean skim_hd_ndt7_measurement(const char *json, guint64 *bytes, guint64 *us);

G_END_DECLS
