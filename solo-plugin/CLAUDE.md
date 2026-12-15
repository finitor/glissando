# Working on the Solo plugin

This fork of baitisj/glissando exists only to build Glissando as a protocol plugin for Solo (finitor/solo). The root
CLAUDE.md is upstream's (Jeff's) and describes the Glissando app; it applies here only where the plugin uses the same
code (`modem/`, `app/src/text_messaging/`).

- Keep every change in `solo-plugin/` and `.github/` (the fork's front page is `.github/README.md`, which GitHub shows
  in place of upstream's README). Never edit upstream's files, `.gitignore` included, so merges from upstream stay
  clean. A fix the plugin needs in upstream code belongs in a PR to baitisj/glissando.
- `solo_abi/solo/*.h` are copies of Solo's ABI headers (`core/solo/` in finitor/solo). Refresh them when Solo's ABI
  changes, and say in CHANGELOG.md which Solo the plugin needs.
- Solo drives the plugin in three ways: `step()` when it is the protocol in use, `probe_idle()` when it is only watched,
  and on an idle station, as the broadcast owner, both in the same tick with the same samples. Feed each sample to the
  receiver once (`step()` after a probe with the probe's samples only plays out), and while only watching hold back
  acknowledgements and pongs until `activate_from_idle()`.
- Test with `ctest` in the plugin's build. For anything about timing or calls, also run two Solo hosts joined by named
  pipes (`--audio-io pipe:IN,OUT`, `--plugin-dir`, `--plugins glissando`), with one host only watching.
  Before a release, run `interop/bench.sh` (the plugin against the app's own chat code) and put the result in
  CHANGELOG.md.
- Releases: see README.md, "Release". Tags are `solo-plugin-v<version>`.
