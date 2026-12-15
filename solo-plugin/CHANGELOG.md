# Changelog: Glissando plugin for Solo

## 0.1.0 (unreleased)

The first version. Built from upstream Glissando at `d72ffd1` (the 1.0.0 app's chat layer), and it chats with
the Glissando 1.0 app. It was tested against the app's own chat code, unmodified, joined to Solo by pipes (see
`interop/`) over a clean channel. CQs at all five tempos, pings, messages and acknowledgements work both ways. With
Solo only watching for Glissando, the app's CQ is heard, its ping answered, and its message read and acknowledged. A
broadcast with a frame lost shows the rest, with "..." for the gap. Not yet tried with the installed app over sound
cards, or on the air.

- CQ and group broadcasts, conversations with acknowledgements and retries, calls while idle, ping, the five tempos
  and automatic tempo, Monitor telemetry with the melody on the tone wheel, and the app's icon.
- Loads in any Solo with plugin ABI v1. Solo 0.6.1 or newer is needed for the File button to go away in Glissando
  sessions, and for a ping to be answered while Solo only watches for Glissando.
- Declares no file transfer (`SOLO_PROTO_CAP_NO_FILE_TRANSFER`) and refuses `listen_cap`, being about 560 Hz wide.
