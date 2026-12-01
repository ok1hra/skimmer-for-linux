# web/jtty — the JTTY receive log from WIFILT

A copy (not a submodule) of WIFILT's browser module that shows JTTY
messages the way WSJT-X does — UTC, SNR, audio frequency, text, one line a
message that grows in place while its frames arrive — used unchanged by the
waterfall's JTTY palette (`web/jtty-palette.js`). IonoSpotter decodes on
the server (`ionospotter-jttyd`, WSJT-X's own receiver — `vendor/wsjtx-jtty`)
and the palette feeds this module's store with `/api/jtty`'s messages.

| file           | what                                                        |
|----------------|-------------------------------------------------------------|
| jtty-rxlog.js  | `JttyRxLog`: the message store (by id, updated in place) and the view (lines, tokens, growing/expired marks) |

- Upstream: https://github.com/ok1hra/wifilt, `data/` (© 2026 RemoteQTH.com)
- Pinned commit: cfffacbaf9592613aea8722143773d78f2396df6 (2026-10-29) —
  WIFILT's JTTY port follows WSJT-X v3.3.0-beta5 d89fe30ca, the same pin
  as `vendor/wsjtx-jtty`
- sha256: jtty-rxlog.js `d1144e1bc161a0ce5e51a0ec3b232b585dee5b846ba6e808fdf9be3aff4cea18`
- License: GPL-3.0-or-later, the same as this project.

Do not edit it here: a fix goes to WIFILT first and is copied back (as
`web/rtty/`, `web/js8/`). The palette — polling, the dial, the
waterfall's stamps — is IonoSpotter's own, in `web/jtty-palette.js`.
