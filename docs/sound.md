# DOOM Sound Architecture

DOOM's Linux port can produce sound two different ways, chosen **at compile
time** by a macro in [doomdef.h](../linuxdoom-1.10/doomdef.h):

```c
// doomdef.h:77-85
// Do or do not use external soundserver.
// The sndserver binary to be run separately
//  has been introduced by Dave Taylor.
// The integrated sound support is experimental,
//  and unfinished. Default is synchronous.
// Experimental asynchronous timer based is
//  handled by SNDINTR.
#define SNDSERV  1
//#define SNDINTR  1
```

As shipped, `SNDSERV` is defined and `SNDINTR` is commented out, so the
binary built from this tree talks to the standalone
[sndserv/](../sndserv) process described in the
[CODEBASE.md](../CODEBASE.md) top-level table. This document covers both
modes, but focuses on the `SNDSERV` one since that's what actually runs.

All of the game logic that *decides* what should make noise lives in
[s_sound.c](../linuxdoom-1.10/s_sound.c) (module prefix `s_`, per
CODEBASE.md). It never talks to hardware or a pipe directly — it only calls
through the `I_*` interface declared in
[i_sound.h](../linuxdoom-1.10/i_sound.h) and implemented in
[i_sound.c](../linuxdoom-1.10/i_sound.c), which is where the `#ifdef SNDSERV`
fork happens.

## 1. Why sound was split into a separate process

[sndserv/README.sndserv](../sndserv/README.sndserv) gives the rationale
directly, in its entirety:

> This is the soundserver as used by the original Linuxdoom release. I
> separated the source from the actual Linuxduum source. For various reasons
> the separate sound process seems to give the best results - both
> synchronous and timer driven output demonstrate glitches. These might
> either be timing issues, or introduced by the changes I made to the linux
> sound code while merging it back into the main tree.
>
> Note that neither John Carmack nor Dave Taylor are responsible for the
> current sound handling.

In other words: both in-process approaches available at the time —
synchronous mixing on the main game loop's cadence, or an
`SIGALRM`/`setitimer`-driven asynchronous mixer (`SNDINTR`, still present in
[i_sound.c](../linuxdoom-1.10/i_sound.c):901-985) — produced audible
glitches on the Linux port. Moving the mixer into its own process, fed by a
tiny one-way command stream, sidesteps the timing coupling between game
simulation, `/dev/dsp` writes, and X11/rendering that was apparently causing
the problem.

## 2. The game-side dispatch pipeline (`s_sound.c`)

This part is identical regardless of which `I_*` backend is compiled in.

- `S_StartSound(origin, sfx_id)` ([s_sound.c:397-408](../linuxdoom-1.10/s_sound.c))
  just forwards to `S_StartSoundAtVolume` with the current `snd_SfxVolume`.
- `S_StartSoundAtVolume` ([s_sound.c:254-395](../linuxdoom-1.10/s_sound.c))
  does the real work:
  - Looks up `sfxinfo_t* sfx = &S_sfx[sfx_id]` (the table from
    [sounds.c](../linuxdoom-1.10/sounds.c)/[sounds.h](../linuxdoom-1.10/sounds.h),
    see §7 below).
  - If `origin` isn't the listener itself, calls `S_AdjustSoundParams()` to
    compute audibility/volume/separation (see below); if that returns 0 the
    sound is dropped without ever reaching `I_StartSound`.
  - Applies small random pitch jitter for chainsaw and most other sounds
    (s_sound.c:326-346).
  - Allocates a logical channel via `S_getChannel()` (s_sound.c:827-875).
  - Calls `I_StartSound(sfx_id, volume, sep, pitch, priority)`
    (s_sound.c:389-394) — this is the only point where control crosses into
    the platform layer.
- **3D positional audio math**, `S_AdjustSoundParams()`
  (s_sound.c:752-818), all in 16.16 fixed point:
  - Fast Euclidean distance approximation: `adx + ady - (min(adx,ady)>>1)`
    (s_sound.c:771), clipped against `S_CLIPPING_DIST` (1200 map units,
    s_sound.c:55) — beyond that, the sound is inaudible and dropped
    (except on map 8, a special case).
  - Angle from listener to source via `R_PointToAngle2`, converted to a
    fine-angle index and looked up in `finesine[]` to produce stereo
    separation: `*sep = 128 - (FixedMul(S_STEREO_SWING, finesine[angle]) >>
    FRACBITS)` (s_sound.c:793).
  - Volume falls off linearly between `S_CLOSE_DIST` (160 units, full
    volume) and `S_CLIPPING_DIST` (s_sound.c:796-815).
- `S_UpdateSounds(listener)` (s_sound.c:519-613) runs **every frame**
  (called unconditionally from `D_DoomLoop`, see
  [d_main.c:392](../linuxdoom-1.10/d_main.c)) and, for each active logical
  channel, recomputes volume/separation/pitch as the emitter moves and
  calls `I_UpdateSoundParams(handle, volume, sep, pitch)` — **but see §6**:
  this call is a no-op in the shipped binary, in *both* backends.
- Two independent notions of "channel" exist and are easy to conflate:
  - `numChannels` in `s_sound.c` is the number of logical/game channels,
    configured via the `snd_channels` config default of **3**
    ([m_misc.c:282](../linuxdoom-1.10/m_misc.c)).
  - `NUM_CHANNELS` (i_sound.c:94) / the hardcoded `8` in
    [sndserv/soundsrv.c](../sndserv/soundsrv.c) is the number of physical
    software-mixing channels inside the `I_*` layer, unrelated to the
    config value above.
- A stray macro name: `S_StartSoundAtVolume` guards its data-cache-check
  block with `#ifndef SNDSRV` (s_sound.c:367), not `#ifndef SNDSERV`.
  `SNDSRV` is never defined anywhere in this tree, so that block is
  **always** compiled in. Under `SNDSERV`, `sfx->data` is never populated
  (see §7), so `!sfx->data` is always true and every single sound played
  prints `"S_StartSoundAtVolume: 16bit and not pre-cached - wtf?\n"` to
  stderr (s_sound.c:371-372). This looks like a genuine typo left over from
  refactoring, not intentional behavior.

Music goes through a visibly separate path — `S_StartMusic`/`S_ChangeMusic`
(s_sound.c:644-686) — that caches a `d_<name>` lump via `W_CacheLumpNum` and
calls `I_RegisterSong`/`I_PlaySong`. See §8: none of this reaches either
sound backend in a meaningful way.

## 3. The `I_*` boundary and its two backends

[i_sound.h](../linuxdoom-1.10/i_sound.h) declares the platform contract:
`I_InitSound`, `I_StartSound`, `I_StopSound`, `I_SoundIsPlaying`,
`I_UpdateSoundParams`, `I_UpdateSound`/`I_SubmitSound`, `I_ShutdownSound`,
plus a separate music block (`I_InitMusic`, `I_PlaySong`, etc.). Every one
of these is implemented in [i_sound.c](../linuxdoom-1.10/i_sound.c), and
`priority` is dropped on the floor immediately inside `I_StartSound`
(`priority = 0; // UNUSED`, i_sound.c:480) in both backends — despite
`s_sound.c` computing a real priority value.

| | Non-`SNDSERV` (`#else` branch) | `SNDSERV` (default, shipped) |
|---|---|---|
| Output device | Opens `/dev/dsp` directly via OSS ioctls | Delegates entirely to the child `sndserver` process |
| Where mixing happens | In-process, `I_UpdateSound()` | In the child process's own `mix()` |
| `I_StartSound` | Calls `addsfx()` directly (function call) | Writes a text command to a pipe |
| `I_StopSound` | Comment describes intended behavior but body is a no-op (`handle = 0;`) either way | Same no-op |
| `I_SoundIsPlaying` | `return gametic < handle;` (same stub in both) | Same |
| Data flow | Game process pre-caches raw PCM from the WAD at startup | Game process never loads PCM; child process re-reads the WAD independently |

### 3a. In-process backend (`#else`, OSS `/dev/dsp`)

- `I_InitSound()` (i_sound.c:758-824, under `#else`) opens `/dev/dsp`
  O_WRONLY, configures fragment size, resets, sets 11025 Hz / stereo /
  `AFMT_S16_LE` via `myioctl()` (i_sound.c:768-793), then **pre-caches every
  sound effect** by looping `i=1..NUMSFX` and calling `getsfx()`
  (i_sound.c:799-813), which pulls the `ds<name>` lump via
  `W_CacheLumpNum`, copies it into zone memory padded to a multiple of
  `SAMPLECOUNT` (512) with `0x80` (silence for unsigned 8-bit samples), and
  stores the pointer in `S_sfx[i].data`.
- `I_StartSound()` (i_sound.c:495) calls `addsfx(id, vol,
  steptable[pitch], sep)` directly — a normal function call, no IPC.
  `addsfx()` (i_sound.c:264-381) picks one of 8 internal mixing channels
  (stealing the oldest if all are busy), special-cases the chainsaw/pistol
  family of sounds so only one instance plays at a time
  (i_sound.c:285-306), and computes per-channel left/right volume via an
  `x^2` stereo-separation curve (i_sound.c:357-361) into a precomputed
  `vol_lookup[128*256]` table built by `I_SetChannels()` (i_sound.c:396-424).
- `I_UpdateSound()` (i_sound.c:539-654) is the actual software mixer: for
  each of the 8 channels it fetches the next raw sample, applies the
  left/right volume lookup, accumulates into a shared `mixbuffer`, and
  advances a fixed-point (`channelstepremainder`, 0.16 format) playback
  position so pitch-shifted step rates work.
- `I_SubmitSound()` (i_sound.c:665-670) just `write()`s the mixed buffer to
  `audio_fd`.
- These two are gated in the main loop, [d_main.c:392-405](../linuxdoom-1.10/d_main.c):

  ```c
  // d_main.c:392-405
  S_UpdateSounds (players[consoleplayer].mo);// move positional sounds
  ...
  #ifndef SNDSERV
      // Sound mixing for the buffer is snychronous.
      I_UpdateSound();
  #endif
      // Synchronous sound output is explicitly called.
  #ifndef SNDINTR
      // Update sound output.
      I_SubmitSound();
  #endif
  ```

  Because `SNDSERV` **is** defined in this tree, `I_UpdateSound()` is
  compiled out of the frame loop entirely. But `I_SubmitSound()` is guarded
  only by `SNDINTR` (which is *not* defined), so **it still runs every
  frame under `SNDSERV`** — writing `mixbuffer` (2048 bytes,
  `SAMPLECOUNT*BUFMUL`) to `audio_fd`. Under `SNDSERV`, `audio_fd` is never
  opened (that only happens in the `#else` branch of `I_InitSound`), so it
  keeps its default zero-initialized value — file descriptor 0. Since
  `mixbuffer` is also never written to under `SNDSERV` (the mixer that
  fills it never runs), the net effect is a harmless but pointless
  `write(0, <2048 zero bytes>, 2048)` every single frame — an artifact of
  the two `#ifndef` guards not lining up, not something anyone appears to
  have intended.
- The alternate `SNDINTR` path (i_sound.c:893-985) sets up a ~30ms
  `SIGALRM`/`setitimer` interrupt (`I_SoundSetTimer`) whose handler
  (`I_HandleSoundTimer`) flushes `mixbuffer` asynchronously. It's fully
  implemented but disabled (`//#define SNDINTR 1` in doomdef.h:85) — it's
  presumably one of the two "glitchy" approaches the README refers to.

### 3b. `SNDSERV`: process spawn and the pipe

`I_InitSound()` under `SNDSERV` (i_sound.c:738-757):

```c
// i_sound.c:740-757
char buffer[256];

if (getenv("DOOMWADDIR"))
  sprintf(buffer, "%s/%s",
          getenv("DOOMWADDIR"),
          sndserver_filename);
else
  sprintf(buffer, "%s", sndserver_filename);

// start sound process
if ( !access(buffer, X_OK) )
{
  strcat(buffer, " -quiet");
  sndserver = popen(buffer, "w");
}
else
  fprintf(stderr, "Could not start sound server [%s]\n", buffer);
```

`sndserver_filename` is `"./sndserver "` (note the trailing space, and that
it's a *relative* path — i_sound.c:65). So the command line ends up as
either `./sndserver  -quiet` or `$DOOMWADDIR/./sndserver  -quiet`,
executed via `popen(..., "w")`. `popen()` runs the command through
`/bin/sh -c`, inheriting the game's current working directory and full
environment (including `DOOMWADDIR`), and returns a `FILE*` wired to the
**write end** of a pipe connected to the child's stdin. That `FILE*` is
stored in the global `sndserver` (i_sound.c:64, declared `extern` in
[i_sound.h](../linuxdoom-1.10/i_sound.h):31).

Topology: this is a strictly one-directional pipe, game → child stdin.
There is no pipe wired to the child's stdout back to the game (`popen`
mode `"w"` only redirects stdin), so the server has no channel to report
anything back — no acks, no "sound finished," no error codes. Whatever the
child prints to its own stderr/stdout goes to the terminal, not to the
game process.

**Wire protocol.** Every command is one leading ASCII byte read by
`select()`/`read()` in the server's main loop
([sndserv/soundsrv.c:627-736](../sndserv/soundsrv.c)), switched on in a
`switch (commandbuf[0])` (soundsrv.c:653-716). The game only ever sends two
of these:

| Byte | Sent from (game side) | Wire format | Server-side handling |
|---|---|---|---|
| `p` | `I_StartSound()`, i_sound.c:485: `fprintf(sndserver, "p%2.2x%2.2x%2.2x%2.2x\n", id, pitch, vol, sep)` | `p` + 8 lowercase hex digits (`id`, `pitch`, `vol`, `sep`, each a zero-padded byte) + `\n` = 10 bytes total | soundsrv.c:655-692 reads 9 more bytes, decodes each hex pair (ASCII `'a'-10`/`'0'` subtraction, soundsrv.c:665-680), reassembles `sndnum`/`step`/`vol`/`sep` in that order (soundsrv.c:682-687, matching the game's send order id→pitch→vol→sep), looks `step` up through its own `steptable[]` (soundsrv.c:685), and calls `addsfx(sndnum, vol, step, sep)` (soundsrv.c:689) — this is the *server's own* copy of the same 8-channel mixer described in §3a. |
| `q` | `I_ShutdownSound()`, i_sound.c:699: `fprintf(sndserver, "q\n")` | `q` + 1 byte (the `\n`) | soundsrv.c:694-697 reads and discards the trailing byte, sets `waitingtofinish = 1`. The main loop then stops polling for new commands (soundsrv.c:631 `if (!waitingtofinish)`), keeps mixing until all 8 channels drain (soundsrv.c:728-734), then calls `quit()` (soundsrv.c:573-578), which calls `I_ShutdownMusic()`/`I_ShutdownSound()` (the [linux.c](../sndserv/linux.c) versions, closing `/dev/dsp`) and `exit(0)`. |

A third command the server understands but **the game never sends**:

| Byte | Wire format | Behavior |
|---|---|---|
| `s` | `s` + 2 raw ASCII bytes + 1 more (discarded) byte | soundsrv.c:699-711. This is a debug/dump feature: it reads 3 bytes, null-terminates after the first two (`commandbuf[2] = 0`), and uses those first two **raw, un-decoded** characters directly as a 2-character filename passed to `open(..., O_CREAT\|O_WRONLY, 0644)`. It then decodes those *same two bytes* a second time as a hex pair to get a sound number (`sndnum`), and `write()`s that sound's raw, padded PCM sample data (`S_sfx[sndnum].data`, length `lengths[sndnum]`) to the file it just opened. In other words: sending `s1a<byte>` dumps sound `0x1a`'s raw sample bytes to a file literally named `1a` in the server's cwd. Grepping [i_sound.c](../linuxdoom-1.10/i_sound.c) confirms there's no `fprintf(sndserver, "s...")` anywhere — this path is reachable only if something else writes to the pipe (e.g. manually, for debugging the sample data), not part of normal play. |

Any other first byte hits `default:` and just logs "Did not recognize
command" (soundsrv.c:713-715) — no state change, and again no error
propagates back to the game since there's no return channel.

### 3c. What "fire-and-forget" costs the higher layers

Because the pipe carries commands one-way with no acknowledgement and no
"sound finished" event, the interface functions that would need that
information degrade to guesses or stubs — and this is true even in the
non-`SNDSERV` backend, since these bodies aren't `#ifdef`-split:

- `I_StopSound(int handle)` (i_sound.c:505-514) is entirely a no-op
  (`handle = 0;`) in *both* backends. There's no way to tell the child
  process (or, for that matter, the in-process mixer's design intent) "stop
  this specific instance" via the shipped code path.
- `I_SoundIsPlaying(int handle)` (i_sound.c:517-521) is `return gametic <
  handle;` — literally described in-source as `// Ouch.`. Under `SNDSERV`,
  `I_StartSound` returns `id` (i_sound.c:489) — the small (1-108-ish)
  `sfxenum_t` value — as the "handle". Since `gametic` increments once per
  35 Hz tic for the entire life of the process and is never reset
  (declared at [g_game.c:123](../linuxdoom-1.10/g_game.c), only
  `levelstarttic` is snapshotted from it), `gametic` exceeds any such
  handle value within a few seconds of the process starting. In practice,
  `I_SoundIsPlaying()` reports "not playing" almost immediately after a
  sound starts, well before it could plausibly have finished, for nearly
  the entire life of a play session.
- `S_UpdateSounds()` (s_sound.c:519-613) treats a channel as still active
  only while `I_SoundIsPlaying()` says so; given the above, it frees
  logical channels via `S_StopChannel()` almost immediately, which also
  means it rarely calls `I_UpdateSoundParams()` at all for a sound past its
  first instant.
- `I_UpdateSoundParams()` (i_sound.c:674-688) — the function that's
  supposed to push a moving emitter's recomputed volume/separation/pitch to
  an already-playing sound — is unconditionally a no-op (`handle = vol =
  sep = pitch = 0; // UNUSED`) in the shipped code, again in *both*
  backends, not just `SNDSERV`. So even setting aside the point above, the
  positional-audio math in `S_AdjustSoundParams()` only ever affects a
  sound at the instant it starts; the "chase the moving monster" recompute
  that `S_UpdateSounds()` performs every frame never reaches the mixer.

## 4. How the sound server gets its actual audio data

The pipe carries only tiny playback *commands* — never sample bytes. The
child process loads the actual `.wad` and decodes sound-effect lumps
itself, completely independently of the game process:

- `main()` ([sndserv/soundsrv.c:588-740](../sndserv/soundsrv.c)) calls
  `grabdata(c, v)` (soundsrv.c:611), which re-implements the game's own
  IWAD search:

  ```c
  // sndserv/soundsrv.c:320-376 (abridged)
  doomwaddir = getenv("DOOMWADDIR");
  if (!doomwaddir)
      doomwaddir = ".";
  // builds doom1wad, doomwad, doomuwad, doom2wad, doom2fwad
  // as "<doomwaddir>/<name>.wad"
  ...
  if (! access(doom2fwad, R_OK) )       name = doom2fwad;
  else if (! access(doom2wad, R_OK) )   name = doom2wad;
  else if (! access(doomuwad, R_OK) )   name = doomuwad;
  else if (! access(doomwad, R_OK) )    name = doomwad;
  else if (! access(doom1wad, R_OK) )   name = doom1wad;
  else { fprintf(stderr, "Could not find wadfile anywhere\n"); exit(-1); }

  openwad(name);
  ```

  This is byte-for-byte the same `$DOOMWADDIR`-relative filename and
  priority order (`doom2f` → `doom2` → `doomu` → `doom` → `doom1`) used by
  the game's own `IdentifyVersion()` in
  [d_main.c:563-707](../linuxdoom-1.10/d_main.c) (see d_main.c:658-700 for
  the matching `access()` chain) — but it's a **separately hand-copied
  implementation**, not shared code. Nothing passes the resolved WAD path
  between the two processes via argv or env; `popen("./sndserver -quiet",
  "w")` (i_sound.c:754) passes no WAD-related argument at all. The two
  processes end up agreeing only because they inherit the same
  environment and working directory from the shell that launched the game,
  and both hardcode the identical search heuristic. If `DOOMWADDIR` or the
  cwd ever differed between the two (unusual, but not structurally
  prevented), they could silently load different WADs.
- `openwad()`/`loadlump()`/`getsfx()` in
  [sndserv/wadread.c](../sndserv/wadread.c) are a from-scratch WAD reader —
  they do **not** reuse [w_wad.c](../linuxdoom-1.10/w_wad.c)'s
  `W_CacheLumpNum` machinery (zone allocator, lump caching, purge tags);
  the sound server has no dependency on `z_zone.c` at all. It reads the
  WAD header, builds a flat `lumpinfo_t` table (wadread.c:152-195,
  including its own big-/little-endian swap helpers, dead code on the
  little-endian Linux/x86 target this was actually built for), and on
  `getsfx()` (wadread.c:230-256) loads a `ds<name>` lump and pads it to a
  multiple of `SAMPLECOUNT` with `0x80` — the same padding convention as
  the game's own `getsfx()` in [i_sound.c:185-251](../linuxdoom-1.10/i_sound.c).
- `initdata()` (soundsrv.c:537-568) rebuilds `steptable[256]` and
  `vol_lookup[128*256]` with the exact same formulas as
  `I_SetChannels()` in [i_sound.c:396-424](../linuxdoom-1.10/i_sound.c)
  (`pow(2.0, i/64.0)*65536.0` for the step table, `(i*(j-128)*256)/127`
  for the volume table) — another lookup table that's duplicated
  source, kept in sync only by having been copy-pasted once.
- The server's `addsfx()`/`mix()` (soundsrv.c:418-509, 142-299) are, in
  effect, the *same* 8-channel software mixer as the non-`SNDSERV`
  in-process backend in `i_sound.c` (down to the chainsaw/pistol
  single-instance special case, soundsrv.c:436-453) — just compiled into a
  separate binary and driven by the `p`/`q` text protocol instead of being
  called directly by `S_StartSoundAtVolume`. [sndserv/linux.c](../sndserv/linux.c)
  provides that process's own `/dev/dsp` output (`I_InitSound`,
  `I_SubmitOutputBuffer`, `I_ShutdownSound`), structurally identical to the
  ioctl sequence in `i_sound.c`'s non-`SNDSERV` branch.

So the sound server is best understood as *the non-`SNDSERV` in-process
mixer, relocated into its own process*, with the WAD load and channel-fill
calls it used to receive as C function calls now arriving as tiny hex-coded
text commands over a pipe instead.

## 5. Music: a separate story, and mostly fictional

Music is dispatched through a visibly different path in `s_sound.c`
(`S_StartMusic`/`S_ChangeMusic`, s_sound.c:644-686) than sound effects, and
it does **not** share the `p`/`q`/`s` pipe protocol at all — there is no
music-related command anywhere in
[sndserv/soundsrv.c](../sndserv/soundsrv.c)'s `switch` statement, and
nothing in `s_sound.c` writes to `sndserver` for music.

Looking at what the music `I_*` functions actually do in
[i_sound.c:830-889](../linuxdoom-1.10/i_sound.c) (declared unconditionally,
not split by `SNDSERV`/`SNDINTR` at all):

```c
// i_sound.c:830-889 (abridged)
void I_InitMusic(void)		{ }
void I_ShutdownMusic(void)	{ }

void I_PlaySong(int handle, int looping)
{
  handle = looping = 0;              // UNUSED
  musicdies = gametic + TICRATE*30;
}
void I_StopSong(int handle) { handle = 0; looping = 0; musicdies = 0; }
int  I_RegisterSong(void* data) { data = NULL; return 1; }
int  I_QrySongPlaying(int handle)
{ handle = 0; return looping || musicdies > gametic; }
```

`S_ChangeMusic()` still faithfully caches the `d_<name>` music lump via
`W_CacheLumpNum` (s_sound.c:679) and calls `I_RegisterSong`/`I_PlaySong`,
but none of that data is ever handed to any audio device or to the sound
server — `I_RegisterSong` ignores the data pointer entirely, and
`I_PlaySong` only arms a 30-tic-per-`TICRATE` countdown (`musicdies`) used
solely so `I_QrySongPlaying` can pretend a song is "playing" for bookkeeping
purposes. The sound server process also calls `I_InitMusic()`/
`I_ShutdownMusic()` (from [linux.c:67-69,116-118](../sndserv/linux.c)),
which are likewise empty stubs there.

Net effect: **this Linux release produces no music at all**, in either sound
backend — the header comment on `I_SetMusicVolume` (i_sound.c) and the
block comment over the whole music section (`"MUSIC API. Still no music
done. Remains. Dummies."`, i_sound.c:830-834) say as much directly.

## 6. Sound-effect lookup tables (`sounds.c`/`sounds.h`)

[sounds.h](../linuxdoom-1.10/sounds.h) defines the two enums that index
every table in the sound system: `sfxenum_t` (`sfx_None` .. `NUMSFX`,
sounds.h:177-289) and `musicenum_t` (`mus_None` .. `NUMMUSIC`,
sounds.h:99-170), plus the `sfxinfo_t`/`musicinfo_t` structs
(sounds.h:30-84) that carry name, priority, link/alias info, and a runtime
`data`/`usefulness`/`lumpnum` slot filled in at load time.
[sounds.c](../linuxdoom-1.10/sounds.c) instantiates the actual tables,
`S_sfx[]` (sounds.c:114 onward) and `S_music[]` (sounds.c:37-113), as
static data generated by "a sound utility" (per the file's own header
comment) from the DOOM II asset list — e.g. `{ "pistol", false, 64, 0, -1,
-1, 0 }` for `sfx_pistol` (sounds.c:119). [sndserv/sounds.c](../sndserv/sounds.c)/
[sndserv/sounds.h](../sndserv/sounds.h) are a separate copy of the same
tables compiled into the server binary, again independently rather than
shared — consistent with the sound server being a fully standalone
executable (its own [Makefile](../sndserv/Makefile), own object files under
`sndserv/linux/`) rather than something linked against the main engine.

## Summary

```
S_StartSound()                 s_sound.c
   -> S_StartSoundAtVolume()   s_sound.c:254   (audibility, pitch jitter, channel alloc)
      -> S_AdjustSoundParams() s_sound.c:752   (fixed-point distance/angle -> vol/sep)
   -> I_StartSound()           i_sound.c:470   <-- platform boundary
        SNDSERV:  fprintf(sndserver, "p%2.2x%2.2x%2.2x%2.2x\n", id, pitch, vol, sep)
                        |
                        | one-way pipe (popen "w"; game -> child stdin only)
                        v
                  sndserv/soundsrv.c main() select()/read() loop
                     case 'p': decode hex -> addsfx() -> mix() -> /dev/dsp (own process)
                     case 'q': drain channels, exit
        non-SNDSERV: addsfx() directly -> I_UpdateSound() mixes -> I_SubmitSound() -> /dev/dsp
```

Because the pipe is one-directional and carries no acknowledgements, the
game side can start sounds and ask the server to quit, but it can never
learn what the server is actually doing — which is why `I_StopSound` is a
no-op and `I_SoundIsPlaying` falls back to a `gametic`-vs-`handle` guess
rather than a real query. Both processes separately, redundantly load the
same WAD file (rather than the sample data moving over the pipe) using
independently hand-copied copies of the same `$DOOMWADDIR`-based search
logic, and music never reaches either backend in a functional form.
