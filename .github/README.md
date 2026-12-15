# Glissando plugin for Solo

**This fork builds a plugin for [Solo](https://github.com/finitor/solo), the HF modem runtime. It is not a standalone
Glissando.** For the Glissando app itself (the 1950s "Chaotica" console and its installers), go
to [baitisj/glissando](https://github.com/baitisj/glissando).

[Glissando](https://github.com/baitisj/glissando), by Jeff Baitis (AG7EW), is a weak-signal HF mode for keyboard
chat that sounds like a melody: each symbol glides from one note of a scale to the next. This plugin puts that chat
into Solo, beside SoloEngine, ARDOP and AX.25:

- **CQ and group broadcasts** in Solo's Chat tab, and over Solo's KISS and REST interfaces.
- **Conversations with one station.** Each line you type goes out as a chat message, acknowledged and resent until it
  arrives.
- **Calls while idle.** Solo listens for Glissando beside its other protocols, and when a station calls you it hands
  Glissando the radio.
- **Ping**, with the signal-to-noise ratio both ways.
- **Tempos** from Adagio (55 s a frame) to the Presto duet, or automatic, following the path.
- Every frame heard in Solo's Monitor, with its melody on the tone wheel, under the Glissando icon.

On the air it is Glissando's own chat, and it works with the Glissando 1.0 app. In a bench test, the plugin in Solo
and the app's own chat code heard each other's CQs at all five tempos, answered each other's pings, and delivered and
acknowledged messages both ways. A broadcast with a lost frame showed the rest of the text on both ends. The bench
joins them in software over a clean channel. It hasn't yet been tried against the installed app over sound cards, or
on the air. See [`solo-plugin/interop/`](../solo-plugin/interop/README.md).

## About Glissando

Upstream's own README is still in this fork, unchanged, as [`README.md`](../README.md) at the top of the tree;
GitHub just shows this page in its place. It and upstream's [`docs/`](../docs) explain the mode itself:

- [`README.md`](../README.md): what Glissando is and how it sounds, its scales, and why it was made.
- [`docs/DESIGN.md`](../docs/DESIGN.md): why it is built as it is, with measured sensitivity for every tempo.
- [`docs/HOW_IT_HEARS.md`](../docs/HOW_IT_HEARS.md): the receiver explained from first principles.
- [`docs/CHORDS.md`](../docs/CHORDS.md) and [`docs/CW_TAIL.md`](../docs/CW_TAIL.md): how a keying opens and ends.

Where those pages talk about the app's console, windows and installers, they mean the app, not this plugin.

## Install

1. Download the zip for your computer from [Releases](https://github.com/finitor/glissando/releases): `macos-arm64` (Apple Silicon),
   `macos-x86_64` (Intel Mac), `linux-x86_64` or `windows-x86_64`. Check it against the release's `SHA256SUMS`.
2. Unzip it. You get a folder called `glissando`.
3. **macOS only:** a downloaded plugin is quarantined, and macOS won't let Solo load it until you clear that:

       xattr -dr com.apple.quarantine glissando

4. Move the `glissando` folder into Solo's plugin folder (make the folder if it isn't there):

   | System | Plugin folder |
   |---|---|
   | macOS | `~/Library/Application Support/solo/plugins/` |
   | Linux | `~/.local/share/solo/plugins/` (or `$XDG_DATA_HOME/solo/plugins/`) |
   | Windows | `%LOCALAPPDATA%\solo\plugins\` |

5. Restart Solo. Glissando shows under **Settings → Plugins** and as a waveform in the **Chat** tab.

It loads in any Solo with plugin ABI v1. Two things need a Solo newer than 0.5.0: hiding the File button in
Glissando sessions, and answering a ping while Glissando is only listening, not your TX waveform.

## Use

- **Call CQ or chat in a group:** in the Chat tab, pick **Glissando** as the TX waveform.
- **Talk to one station:** call it in the Chat tab. Nothing is sent until you type; each line is a message.
- **Be called:** turn on **Auto-Accept**. Glissando listens whether or not it is your TX waveform.
- **Ping:** the Ping button, with Glissando chosen.

Settings (Solo's plugin options): `gear` (`auto`, or `1` Adagio to `5` Presto duet), `scale` (`pentatonic`, or the
villain's `wholetone`, `diminished` and `diabolus`), `tuning_offset_hz`, `chords` (the opening and closing chords),
`listen_all_gears` and `grid`.

Limits:

- **No files.** Glissando sends text at 1 to 11 bit/s, so Solo hides the File button in its sessions.
- **About 560 Hz wide**, whatever the session's bandwidth limit: Solo warns that it can't be held to 500 Hz.
- **Text only**, up to 312 characters a message. Longer lines are split.
- Stations hear it only with this plugin or the Glissando app: a Solo without the plugin doesn't.

## Build it yourself

The plugin's source, tests and packaging are in [`solo-plugin/`](../solo-plugin/README.md). In short, with CMake 3.24
or later and a C++20 compiler:

    cmake -S solo-plugin -B build-solo-plugin -DCMAKE_BUILD_TYPE=Release
    cmake --build build-solo-plugin -j
    ctest --test-dir build-solo-plugin --output-on-failure

## This fork and upstream

Everything here that isn't upstream Glissando lives in `solo-plugin/` and `.github/`. Upstream's files are left as
they are, so the fork follows [baitisj/glissando](https://github.com/baitisj/glissando) by merging. Report problems
with the plugin, or with Glissando in Solo, here. Problems with the Glissando app belong upstream.

## Licence

The plugin is LGPL-2.1 (`app/COPYING`), because it includes the Glissando app's chat layer. The modem (`modem/`) is
MIT (`LICENSE`), and parts of the chat layer carry FreeDV's BSD-style notice. Each release zip carries these licences
and a `NOTICE.txt`. Solo loads the plugin at run time through its C plugin interface, so Solo and the plugin stay
under their own licences.
