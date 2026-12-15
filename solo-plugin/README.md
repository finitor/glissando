# Glissando for Solo

A protocol plugin that puts Glissando chat into [Solo](https://github.com/finitor/solo), the HF modem runtime. It
implements Solo's protocol plugin ABI v1 (`solo_abi/solo/protocol_plugin.h`). Solo loads it at run time like its
AX.25 and ARDOP plugins, and it shows in the Chat tab beside them.

On the air it is the Glissando app's chat: the same frames, melodies, acknowledgements and retries. A Solo station
and a station running the Glissando app can chat with each other.

## What Solo gets

| Solo | Glissando |
|---|---|
| CQ and `#GROUP` broadcasts (Chat tab, KISS, REST) | Broadcast chat messages. The grid square goes out as a locator |
| A connected session | A conversation with one station. Each line typed is one chat message, acknowledged and retried. Nothing is sent when the session opens or closes |
| Called while watching | A message addressed to us. Solo hands us the radio, and the acknowledgement goes out |
| Ping | The app's ping, with the SNR both ways |
| Modes | `glissando-g1` (Adagio, 55 s a frame) to `glissando-g5` (Presto duet), and `glissando-auto`, which follows the path |
| Monitor | Each frame decoded, with its SNR, offset and melody (the tone wheel) |

The plugin sets `SOLO_PROTO_CAP_NO_FILE_TRANSFER`. At 1 to 11 bit/s a file is hopeless, so Solo offers no File
button during its sessions. It does not set a bandwidth: Glissando is about 560 Hz wide, so it refuses `listen_cap`,
and Solo logs that it can't be held to a 500 Hz session.

Options (`set_option`, or the plugin's settings in Solo): `gear` (`auto`, `1` to `5`), `scale` (`pentatonic`,
`wholetone`, `diminished`, `diabolus`), `tuning_offset_hz`, `chords`, `listen_all_gears` and `grid`.

## Build

It needs CMake 3.24 or later and a C++20 compiler. It builds the modem from `../modem`, the chat layer from
`../app/src/text_messaging`, and SQLite from its amalgamation (downloaded and checked by CMake), so the plugin is one
file with nothing to install beside it.

    cmake -S solo-plugin -B build-solo-plugin -DCMAKE_BUILD_TYPE=Release
    cmake --build build-solo-plugin -j

For 64-bit Windows, cross-compile with MinGW-w64 (posix threads). On Ubuntu that is `g++-mingw-w64-x86-64-posix`,
whose compilers end in `-posix`:

    MINGW_SUFFIX=-posix cmake -S solo-plugin -B build-solo-plugin-win -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_TOOLCHAIN_FILE=$PWD/solo-plugin/cmake/mingw-w64.cmake
    cmake --build build-solo-plugin-win -j

The Windows DLL links the compiler's runtime in and needs only Windows' own DLLs (Windows 10 or later).

## Test

`glissando_plugin_loopback` loads the plugin as Solo does (dlopen, `solo_protocol_register`, a state buffer, 10 ms
ticks of 8 kHz audio) and joins two copies through simulated air. It covers a CQ, a conversation with
acknowledgements, a call to a station that is only watching, an idle station's broadcast owner (probed and stepped
in the same tick, with the same samples), and a ping:

    ctest --test-dir build-solo-plugin --output-on-failure

It runs where `dlopen` does, so not on Windows.

The `Solo plugin` workflow builds the plugin for Linux, macOS and Windows, and runs this test on Linux and macOS, for a
release tag and for a pull request that touches the plugin. It can also be started by hand from the Actions page.

Plugin to plugin proves only that the plugin agrees with itself. To check it against the Glissando app, run the bench
in [`interop/`](interop/README.md). It joins a Solo host to the app's own chat code, unmodified and without its
windows, by audio pipes, and runs every case both ways. It takes about 16 minutes. Run it before each release.

## Bundle

    solo-plugin/make-bundle.sh build-solo-plugin macos-arm64

writes `build-solo-plugin/dist/glissando-solo-plugin-<version>-<platform>.zip` and its `.sha256`. The zip holds the
`glissando/` folder Solo expects: the library (stripped, and on macOS signed ad hoc), `README.txt`, `NOTICE.txt` and
both licences. The platform names are `linux-x86_64`, `macos-arm64`, `macos-x86_64` and `windows-x86_64`.

## Release

1. Raise the version in `project(... VERSION ...)` in `CMakeLists.txt` and add it to `CHANGELOG.md`, saying which
   Glissando app version it chats with.
2. Tag the commit `solo-plugin-v<version>` and push the tag. The `Solo plugin` workflow
   (`.github/workflows/solo-plugin.yml`) checks the tag against the version, builds and tests each platform, and makes
   a draft release with the four zips and `SHA256SUMS-<version>`.
3. Check the draft and publish it.

Tags carry the `solo-plugin-v` prefix so they never collide with upstream's `v1.0.0` style.

## Licence

LGPL-2.1, as `../app/COPYING`, because it includes the app's chat layer. The modem (`../modem`) is MIT, parts of the
chat layer carry FreeDV's BSD-style notice, and SQLite is public domain; `NOTICE.txt` in each zip says which is which.
The plugin reaches Solo only through Solo's C plugin ABI, and Solo loads it at run time.
