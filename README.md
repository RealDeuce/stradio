# SyncTERM Radio

Pick a station on the boombox, press **Enter**, and keep listening while you use the BBS.
SyncTERM starts playing on ambient channel 16 as soon as the first tracks are
ready. The display shows which file is uploading and how many tracks are queued.
Music continues after the door returns to the BBS.
Press **Enter** on a group such as **[Sierra]** to browse its stations and **Esc**
to go back. Choose **Off** on the main menu to stop and forget the selection.
**Q** anywhere or **Esc** on the main menu leaves playback unchanged.

![The live station chooser in SyncTERM, with the JPEG XL boombox](docs/jxl.png)

[CP437 BIN preview](docs/bin.png) · [Plain text preview](docs/txt.png) · [Sysop guide](SYSOP.md)

## Build

Use a C11 compiler, CMake 3.20 or newer and Git. CMake FetchContent retrieves a pinned
[OpenDoors](https://github.com/RealDeuce/OpenDoors/tree/0c9793eed54db17db37dab44b0c8334b8f3f14b5)
revision from GitHub. The door links OpenDoors statically. No SyncTERM source tree
or audio libraries are required on the BBS.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
cmake --install build --config Release --prefix stage/stradio
```

The socket tests run on Unix with Python 3. Set `STRADIO_SLOW_TESTS=1` when
running CTest to include real-time tests for long uploads, stalled connections
and slow cache listings. These add about five minutes.

On Windows the build produces a native console executable.
Copy the **contents** of the staged directory to the door's
startup directory. See [SYSOP.md](SYSOP.md) for setup, upgrades and station formats.

## Release packages

Pushes to `main` and to tags run `.github/workflows/release.yml`. The workflow
builds from the source archive, tests the packages and keeps the following files
as Actions artifacts. Tag pushes also attach them to the GitHub Release for that tag.

| Package | Contents |
| --- | --- |
| `windows-x86.zip` | 32-bit Windows console build |
| `windows-x64.zip` | 64-bit Windows console build |
| `macos-universal.tar.gz` | macOS 11 or newer, Intel and Apple Silicon |
| `linux-x64.tar.gz`, `linux-arm64.tar.gz` | Linux builds for x86-64 and ARM64 |
| `source.zip`, `source.tar.gz` | Tagged source tree, including the tests and example stations |
| `SHA256SUMS` | Checksums for all seven archives |

Archive names start with `stradio-<tag>-`. Extract a binary package into a fresh
directory and follow the [sysop guide](SYSOP.md). Each contains a complete
`stradio/` installation. Building the source bundles fetches OpenDoors as described above.

## Included stations

| Station | Music | Order |
| --- | --- | --- |
| After Hours (Module) | Electronic and atmospheric MOD, S3M and IT | Shuffle |
| Chipwave (Module) | Chiptune, including reggae dub | Shuffle |
| Classical FM (MIDI) | Bach, Mozart and Chopin | Sequence |
| Silver Screen (MIDI) | Cinematic scores by Tanner Helland | Shuffle |

Each station contains three tracks and a CREDITS.txt file. Keep the credits with
the tracks. The door also sends them to the caller's cache. The Mutopia editions
and the six Mod Archive tracks are marked public domain at the sources listed
with the files. [Tanner Helland's music](https://github.com/tannerhelland/free-music)
is licensed under [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/).

## Components

The checksum and Base64 code comes from SyncTERM revision
`d3f676a96ccf3773f84a5caebfb9d9e74f7e4ec2`. The checksum code is derived from the
RSA Data Security, Inc. MD5 Message-Digest Algorithm. See the notices in
`lib/` or the installed `licenses/` directory. OpenDoors includes its own
LGPL notice. [Artwork notes](docs/artwork.md) describe the supplied screens.
