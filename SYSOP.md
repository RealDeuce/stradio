# SyncTERM Radio sysop guide

## Quick start for Synchronet

1. Install the [built package](README.md#build) in `xtrn/stradio` under your Synchronet directory.
   The executable, `install-xtrn.ini`, `stradio.ini`, `stations/` and `screens/` belong together.
2. Give the BBS account read access to the content and execute permission on the door.
   Create a private, writable `users/` directory beside `stradio.ini`, shared by all nodes.
   The door creates it on first save if the parent is writable.
3. From Synchronet's `exec` directory run the following command and pick a program section.

   ```sh
   jsexec install-xtrn ../xtrn/stradio
   ```

4. Connect remotely with a SyncTERM build supporting **ambient playlists on channel 16**.
   Select **SyncTERM Radio**, choose **Chipwave (Module)** and press Enter.
   When you return to the BBS the music should continue. Reopen the door to change
   stations. A local sysop console cannot play the caller's playlist.

The installer registers one native, multiuser menu entry, `STRADIO`. It uses socket
I/O, ANSI execution requirements, lowercase drop files in the node directory and,
where supported, untranslated I/O and a hidden local display. It prefers BBSDEV.DRP
when the installer defines `XTRN_BBSDEV`. Otherwise it uses WWIV CHAIN.TXT and
Synchronet's raw passthrough socket. Keep the startup directory set to the installed
door directory. Leave the command shell, standard I/O interception and pause on exit off.

### Synchronet launch commands

| Use | Command line |
| --- | --- |
| Station chooser, as installed | `stradio%. --user %0 -D %f -SOCKET %h` |
| Logon, play only a saved station | `stradio%. --start %0 -D %f -SOCKET %h` |
| Logon, offer a choice if none is saved | `stradio%. --auto --user %0 -D %f -SOCKET %h` |

For automatic playback, add **one** separate external program in SCFG with the same
startup directory, drop-file and I/O settings. Give it a unique internal code such
as `STRADLOG`, choose the desired logon command, select the Logon event and enable
Event Only. Keep the original chooser available so callers can change stations.
Run the logon command after any terminal reset in your login sequence.

Synchronet expands `%.` to the executable suffix, `%0` to the unpadded user number,
`%f` to the drop-file path and `%h` to the socket handle. Use the same identifier in
all entries. If your BBS reuses user numbers, clear the old preference when retiring
an account. Do not share a preference directory between unrelated boards.

## Other BBS packages

Use one OpenDoors session per invocation. For example, with a Telnet socket
described by DOOR32.SYS and a BBS-supplied user identifier of 42, run one of these
commands from the door's directory.

```text
stradio --user 42 -D /bbs/node1/door32.sys
stradio --start 42 -D /bbs/node1/door32.sys
stradio --auto --user 42 -D /bbs/node1/door32.sys
```

A launcher providing BBSDEV.DRP sets `BBSDEV_DRP` to its absolute path. OpenDoors
uses that record in preference to a legacy drop file. For a raw socket with
CHAIN.TXT, pass `-D /path/to/chain.txt -SOCKET 7`, replacing 7 with the inherited
socket number. DOOR32.SYS type 2 selects Telnet handling, including CR-NUL or CR-LF
for Enter. Use a raw socket handoff when the BBS already handles Telnet.
The legacy Door32 DLL lacks the counted writes required for uploads.
DOOR32.SYS type 2 supports them.

- With no mode option the door always presents the chooser and highlights the saved station,
  opening its group if necessary.
- `--auto` starts an available saved station silently. A missing preference, removed
  directory or invalid playlist opens the chooser. Choosing Off clears the preference,
  so this mode will ask again at the next login.
- `--start ID` skips the menu and all art. An absent or unavailable selection is a
  silent no-op. Use this mode for logon if callers who chose Off should stay silent.
- Without `--user ID`, interactive and automatic modes use OpenDoors' caller ID.
  This is the exact BBSDEV key or a legacy value such as `42:Jane Smith`.
  Quote IDs containing spaces. An explicit `42` and `42:Jane Smith` are independent.
- `--config FILE` selects an alternate configuration. The default is `stradio.ini`
  in the startup directory. Artwork, stations and preferences are relative to the
  directory containing that file. For example, from a source checkout run
  `build/stradio --config stradio.ini` with the appropriate connection options.

Each preference file has a 32-character hexadecimal name derived from the ID.
It contains the station directory name on line one and the exact caller ID after it.
Renaming the displayed label preserves the preference. Renaming the directory
makes the previous selection unavailable. Updates use a temporary file and rename.
Keep this directory private.

## Add a station

Create a subdirectory such as `stations/nightshift/`. Put your music there and
save the following as `station.txt`. All the files referenced in a playlist must exist.

```text
# The first meaningful line selects playback order.
shuffle
name = Night Shift (Module)

Intro.mod
Late Train.s3m
Last Stop.it
module: encore.song
```

Use `sequence` to repeat the list in order, or `shuffle` for a fresh random order on
each pass. Use one filename per line, with no quotes. Blank lines and full lines
starting with `#` are ignored. Put the optional `name` and `group` lines in either
order after the playback mode and before the first track. The station name defaults
to the directory name.

- Include 1 to 128 entries. Repeated tracks retain their places in the playlist.
- Use filenames directly under the station directory, without path separators.
  Spaces are allowed. Symlinks work for the stations directory, individual stations,
  playlists, music, credits, screens, configuration and user data. The name in
  the playlist determines the type, even if a link points elsewhere. Broken links
  to tracks invalidate the station. Only the immediate station directories are scanned.
- MIDI extensions are `.mid`, `.midi`, `.rmi` and `.rmid`. Use Standard MIDI format 0 or 1.
  Module extensions include `.mod`, `.s3m`, `.xm`, `.it`, `.mptm`, `.mtm`, `.stm`, `.669`,
  `.med`, `.okt`, `.far`, `.ult`, `.amf`, `.mo3` and `.umx`. Matching ignores case.
  Other files use AmbientPCM and require a format supported by the caller's libsndfile.
  Prefix any filename with `pcm:`, `midi:` or `module:` to override detection.
- Include a nonempty `CREDITS.txt` for attribution. The door sends it with the tracks
  and excludes it from playback. Use music you have permission to redistribute.
- Only add links and files you intend to make available to callers. The BBS account
  must be able to read each target. A shared library can live outside the door tree.

### Group stations

Add the same `group` line to each station you want in a submenu. For example,
the following `station.txt` puts King's Quest IV under `[Sierra]`.

```text
sequence
name = King's Quest IV
group = Sierra

intro.mid
castle.mid
```

Group names ignore case. The main menu lists groups and ungrouped stations
alphabetically, with **Off** last. Each group lists its stations alphabetically.
Groups are one level deep. Keep each station in its existing directory under
`stations/`. Adding, renaming or removing a group preserves saved choices and
cached music.

## Customize the screen

Add a `[display]` section for each artwork file. A text example and its corresponding
graphic at an 8 by 16 font follow.

```ini
[display]
file = screens/radio.bin
size = 80x24
menu = 21,7,40,12
normal = 11,0
selected = 0,11
ice = yes
keys = yes

[display]
file = screens/radio.jxl
size = 640x384
menu = 160,96,320,192
normal = 11,0
selected = 0,11
keys = yes
```

- `size` gives width and height. `menu` gives left, top, width and height relative to the art.
  TXT and BIN use one-based character coordinates. JXL uses zero-based pixels.
  The door rounds inward to whole character cells after centering a graphic.
- `.txt` is plain CP437 text with ordinary line endings. `.bin` is row-major CP437
  character/attribute pairs, exactly two bytes per cell without a header or trailer.
  With `ice = yes` (default), attribute bit 7 gives bright backgrounds. With
  `ice = no`, it blinks the foreground. `.jxl` is a JPEG XL image at the declared size.
- `normal` and `selected` are DOS foreground,background pairs. The default pairs
  are 7,0 and 15,1. Colours 0 through 7 are black, blue, green, cyan, red, magenta,
  brown and light grey. Add 8 for bright variants.
- `keys = yes` reserves the final menu row for navigation hints when space permits.
  Omit it to use the full rectangle for stations. Up/Down move one row,
  Page Up/Down move a page and Home/End jump to the endpoints. Enter opens a
  group or plays a station. Off stops playback and clears the choice. Esc returns
  from a group or exits the main menu. Q exits from either menu.
- The largest proportional fit wins. Ties favour JXL, then BIN, then TXT, then file
  order. Artwork stays at native size. The default 640 by 384 graphic leaves room
  for the status line in 640 by 400 mode. With standard 4:3 display correction,
  the visible art has a 25:18 aspect ratio. A built-in text menu covers smaller screens.

## Diagnostics

The door sends errors to standard error and appends them to `stradio.log` beside
the selected configuration file. Each record includes local time and the door's
process ID. Use `--log FILE` to select a different writable path, for example
when the BBS account has read-only access to the door directory. Relative log
paths start in the working directory. If writing the log fails, the door reports
that on standard error and continues.

Add `--debug` temporarily to the existing launch command on the affected node.
For example, an entry using the OpenDoors caller ID can run this command.

```text
./stradio --debug -D %f -SOCKET %h
```

Keep any existing `--user`, `--start` or `--auto` options. The first debug line
records the working directory and configuration before OpenDoors starts. Later
lines identify the connection, preference path, selected station, cache transfers
and playback command. Compare the preference paths in the menu and logon runs.
The path includes a digest of the caller ID. Keep the log private and turn off
debugging after diagnosis. The door sends no log messages to the caller socket.

- If no startup line appears with `--debug`, check the BBS execution log, the
  startup directory and log permissions. For symlinks, check that the BBS process
  can reach the target on the host or in the jail where it runs.
  Synchronet's `!ERROR 2 (No such file or directory) executing: ./stradio` occurs
  before the door starts. From the startup directory on the BBS host, run
  `./stradio --help` as the BBS account. Check the executable link and its
  target if this fails. A missing executable loader can also cause this error.
  On a shared filesystem, absolute links resolve on the machine running the BBS.
  Check `stradio.ini`, `screens/` and `stations/` on that machine as well.
- A socket-mode BBSDEV.DRP contains a descriptor number. The BBS must pass the
  open socket to the door process. Running the door from a separate shell with
  a copy of the file or the same socket number cannot recreate the connection.
  An inheritance error means the descriptor was missing or was not a socket.
  A no-carrier report refers to the door's connection to the BBS.
- Exit status 1 can indicate a lost connection, missing caller ID, failure to
  save the preference, or a failed station cache update in any mode.
  A missing preference with `--start` normally returns 0 without a terminal probe.

## Operation and troubleshooting

- The door probes channel 16. Older terminals may take three seconds to time out.
  A silent launch without a saved station skips the probe entirely.
- The BBS connection must pass ANSI, APC and terminal replies in both directions.
  If the screen looks garbled check terminal encoding, untranslated I/O and the
  declared screen size. The art assumes a CP437-compatible font.
- Some versions of [Synchronet's RLogin gateway](https://gitlab.synchro.net/main/sbbs/-/issues/1528)
  drop line feeds from cache replies. The door uses the 32 hexadecimal digits
  of each checksum to find the end of an entry even when line feeds are missing.
- The door allows 30 seconds for the listing header and another 30 seconds for
  each entry. With `--debug`, the log shows bytes, entries and elapsed time.
  On a malformed reply or timeout the door sends a string terminator and waits
  up to one second for the rest of the reply. Later bytes may reach the BBS.
- The first visit uploads missing music and credits into the caller's per-BBS
  SyncTERM cache under `stradio/`. Subsequent visits compare MD5 file checksums.
  Base64 adds about one third to the transfer size. Keep tracks small for slow
  links. The door rejects empty files and files approaching 384 MiB.
- Uploads pause the OpenDoors inactivity timer. A fresh idle interval starts
  when each upload ends. The caller's BBS time limit still applies.
  The door retries partial writes and stops after 60 seconds without output
  progress. It then gives the command terminator and screen restore up to five
  seconds each and exits without waiting for a key. OpenDoors bounds retries.
  On Windows, a blocking socket write can delay these checks. As a temporary
  workaround, the door enables nonblocking I/O when `SBBSNODE` is set.
  Synchronet restores blocking mode on its passthrough socket when the door exits.
- The door checks the station cache once, then verifies each newly uploaded file
  with a separate checksum request. It delivers credits first. Sequence playback
  starts when the first track is ready and adds tracks in playlist order. Shuffle
  can start with any cached tracks. SyncTERM includes new tracks in the current
  shuffle cycle. If only one song is ready, it may repeat during a slow upload.
- During interactive uploads the display shows the current file, the percentage
  of missing files verified and the number of tracks queued, as space permits.
  Progress updates between files. Credits count as a file, and a repeated song
  counts once per playlist entry but only needs one upload.
- If a cache update fails before playback starts, the previous playlist continues.
  If a later upload fails, the tracks already queued keep playing. In either case
  the saved choice stays unchanged and the door returns status 1. In the menu,
  acknowledge the error to return to the BBS if the connection is still working.
  Check the caller's cache permissions and free space, the local file permissions
  and the transport.
- Playback commands have no per-track success reply. For silence, check SyncTERM's
  quiet setting, audio output, MIDI renderer and soundfont, or libopenmpt for
  modules. SyncTERM skips unplayable tracks. A full terminal reset, channel 16
  flush or disconnect stops the music. Avoid a full reset when returning to the BBS.
- If a station is missing, check the directory, playlist mode, filenames, links
  and entry count. The door writes invalid station diagnostics to standard error.
  If saving fails check write access to `users/` and any linked preference target.
- For upgrades, stage a fresh installation elsewhere first. Back up your INI,
  custom screens, station directories and user data. Merge the supplied examples
  with local changes before switching the startup directory.
