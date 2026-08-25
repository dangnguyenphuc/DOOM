# DOOM Source Code — Codebase Guide

This repository is id Software's original release of the **DOOM** engine source
code, published by John Carmack on **December 23, 1997** and cleaned up for
Linux by Bernd Kreimeier. It is licensed under the **GNU GPL v2**
([LICENSE.TXT](LICENSE.TXT)); Copyright (c) ZeniMax Media Inc. This is the
`linuxdoom-1.10` tree — the only platform the original authors could legally
release, since the DOS version depended on a licensed sound library.

You need real DOOM `.WAD` data files (from a purchased copy of DOOM /
DOOM II / Ultimate DOOM) to actually run the compiled binary — no game
assets ship in this repo.

## Top-level layout

| Directory | Contents |
|---|---|
| [linuxdoom-1.10/](linuxdoom-1.10) | The engine itself — all game logic, rendering, and Linux/X11 platform code. This is the main body of the codebase. |
| [ipx/](ipx) | Standalone IPX network driver used for old DOS-side LAN play (`DOOMNET`/`IPXNET`/`IPXSETUP`). |
| [sersrc/](sersrc) | Standalone serial/modem driver for direct-connect or modem play (`SERSETUP`, `PORT.C`). |
| [sndserv/](sndserv) | A separate out-of-process **sound server** binary. The Linux port shells out to this process for audio because in-process sound mixing was glitchy (see [sndserv/README.sndserv](sndserv/README.sndserv)). |

The `ipx`, `sersrc`, and `sndserv` directories are companion utilities from
the same historical release, not part of the main engine binary — each
builds its own separate executable.

## Building

`linuxdoom-1.10/Makefile` builds a single binary, `linux/linuxxdoom`, with
plain `gcc`:

```
cd linuxdoom-1.10
make            # -> linux/linuxxdoom
```

It links against X11 (`-lXext -lX11`), `-lnsl`, and `-lm`, and expects a
`NORMALUNIX`/`LINUX` build (`i_main.c` → `D_DoomMain()`). Object files land
in `linuxdoom-1.10/linux/`. This is 1997-era C — expect it to need coaxing
(and possibly `-fcommon`, 32-bit assumptions, etc.) on a modern toolchain.

## How the engine is organized

Every file uses a **two-letter module prefix** that tells you which
subsystem it belongs to. This is the key to navigating the ~100 files in
`linuxdoom-1.10/`:

| Prefix | Subsystem | Key files |
|---|---|---|
| `d_` | Top-level game glue, event handling, main loop | [d_main.c](linuxdoom-1.10/d_main.c) (`D_DoomMain`, `D_DoomLoop`), [d_net.c](linuxdoom-1.10/d_net.c) (networking protocol), [d_items.c](linuxdoom-1.10/d_items.c) |
| `g_` | Game-loop state machine — new game / load / save / demo / level transitions | [g_game.c](linuxdoom-1.10/g_game.c) |
| `i_` | **I**nterface — the only platform-specific layer (video, sound, system, networking) | [i_main.c](linuxdoom-1.10/i_main.c) (`main()`), [i_video.c](linuxdoom-1.10/i_video.c) (X11/SHM), [i_sound.c](linuxdoom-1.10/i_sound.c), [i_system.c](linuxdoom-1.10/i_system.c), [i_net.c](linuxdoom-1.10/i_net.c) |
| `m_` | Miscellaneous engine utilities | [m_menu.c](linuxdoom-1.10/m_menu.c) (options UI), [m_misc.c](linuxdoom-1.10/m_misc.c), [m_fixed.c](linuxdoom-1.10/m_fixed.c) (fixed-point math), [m_random.c](linuxdoom-1.10/m_random.c), [m_cheat.c](linuxdoom-1.10/m_cheat.c) |
| `p_` | **P**lay simulation — the actual game world | [p_mobj.c](linuxdoom-1.10/p_mobj.c) (map objects/actors), [p_enemy.c](linuxdoom-1.10/p_enemy.c) (AI), [p_map.c](linuxdoom-1.10/p_map.c)/[p_maputl.c](linuxdoom-1.10/p_maputl.c) (movement & collision), [p_inter.c](linuxdoom-1.10/p_inter.c) (damage/pickups), [p_spec.c](linuxdoom-1.10/p_spec.c) + [p_doors.c](linuxdoom-1.10/p_doors.c)/[p_plats.c](linuxdoom-1.10/p_plats.c)/[p_ceilng.c](linuxdoom-1.10/p_ceilng.c)/[p_floor.c](linuxdoom-1.10/p_floor.c)/[p_lights.c](linuxdoom-1.10/p_lights.c)/[p_switch.c](linuxdoom-1.10/p_switch.c) (level "specials"), [p_pspr.c](linuxdoom-1.10/p_pspr.c) (player weapon sprites), [p_setup.c](linuxdoom-1.10/p_setup.c) (load a level from the WAD), [p_tick.c](linuxdoom-1.10/p_tick.c) (thinker list + save/load), [p_sight.c](linuxdoom-1.10/p_sight.c) (line-of-sight) |
| `r_` | **R**endering — the software 3D renderer | [r_main.c](linuxdoom-1.10/r_main.c) (`R_RenderPlayerView`), [r_bsp.c](linuxdoom-1.10/r_bsp.c) (BSP traversal/clipping), [r_segs.c](linuxdoom-1.10/r_segs.c) (wall columns), [r_plane.c](linuxdoom-1.10/r_plane.c) (floors/ceilings/visplanes), [r_things.c](linuxdoom-1.10/r_things.c) (sprites), [r_data.c](linuxdoom-1.10/r_data.c) (textures/patches/colormaps), [r_draw.c](linuxdoom-1.10/r_draw.c) (framebuffer column/span drawing), [tables.c](linuxdoom-1.10/tables.c) (trig LUTs) |
| `s_` | Sound/music dispatch (game-side) | [s_sound.c](linuxdoom-1.10/s_sound.c), [sounds.c](linuxdoom-1.10/sounds.c) |
| `st_` | Status bar (health/ammo/keys/face) | [st_stuff.c](linuxdoom-1.10/st_stuff.c), [st_lib.c](linuxdoom-1.10/st_lib.c) |
| `hu_` | Heads-up text (chat, messages) | [hu_stuff.c](linuxdoom-1.10/hu_stuff.c), [hu_lib.c](linuxdoom-1.10/hu_lib.c) |
| `am_` | Automap overlay | [am_map.c](linuxdoom-1.10/am_map.c) |
| `wi_` | Intermission ("you killed X% of monsters") screen | [wi_stuff.c](linuxdoom-1.10/wi_stuff.c) |
| `f_` | Finale/ending screens (text crawl, cast call, bunny) | [f_finale.c](linuxdoom-1.10/f_finale.c), [f_wipe.c](linuxdoom-1.10/f_wipe.c) (screen wipe transition) |
| `w_` | WAD file I/O | [w_wad.c](linuxdoom-1.10/w_wad.c) |
| `v_` | Low-level video/patch blitting to a screen buffer | [v_video.c](linuxdoom-1.10/v_video.c) |
| `z_` | Custom **zone memory allocator** | [z_zone.c](linuxdoom-1.10/z_zone.c) |

Files without a subsystem prefix are shared headers: [doomdef.h](linuxdoom-1.10/doomdef.h)
(core types/enums), [doomdata.h](linuxdoom-1.10/doomdata.h) (on-disk WAD map
structures), [doomstat.h](linuxdoom-1.10/doomstat.h) (global game state),
[info.h](linuxdoom-1.10/info.h)/[info.c](linuxdoom-1.10/info.c) (thing/state
tables, generated by an offline tool), [d_englsh.h](linuxdoom-1.10/d_englsh.h)/[d_french.h](linuxdoom-1.10/d_french.h)/[dstrings.h](linuxdoom-1.10/dstrings.h)
(localized UI strings).

`linuxdoom-1.10/FILES2` contains id's own original per-file description list
(from the broader multi-platform release this Linux tree was cut from —
several files it mentions, like the DOS/IRIX/SVGAlib backends, aren't
present here since only the Linux-relevant subset was kept).

## Execution flow

1. **[i_main.c](linuxdoom-1.10/i_main.c)** — `main()` stashes `argc`/`argv`
   and calls `D_DoomMain()`. Nothing else lives here; this is the only
   platform-supplied entry point.
2. **`D_DoomMain()`** in [d_main.c](linuxdoom-1.10/d_main.c) — parses
   command-line params, identifies the game mode (shareware/registered/
   commercial) from which WADs are present, initializes the zone allocator
   (`Z_Init`), loads WAD files (`W_InitMultipleFiles`), sets up video/sound,
   and finally calls `D_DoomLoop()`, which never returns.
3. **`D_DoomLoop()`** (same file, ~line 354) — the real-time frame loop:
   `I_StartFrame` → `I_StartTic`/`D_ProcessEvents` (input) →
   `G_BuildTiccmd` (pack input into a `ticcmd_t`) → `TryRunTics` (advance
   the fixed 35 Hz simulation, possibly running several tics to catch up,
   which is also how network play stays in lock-step) → `S_UpdateSounds` →
   draw + `I_FinishUpdate`.
4. **`G_Ticker()`** in [g_game.c](linuxdoom-1.10/g_game.c) drives per-tic
   game-state transitions (new game, load/save, level exit, demo playback)
   and, during normal play, calls into `P_Ticker()` which walks the
   **thinker list** ([p_tick.c](linuxdoom-1.10/p_tick.c)) — the linked list
   of every active map object, moving platform, door, light, etc. Each
   thinker is a small per-tic update function; this is DOOM's "entity
   update" mechanism.
5. Rendering is entirely separate from simulation: **`R_RenderPlayerView()`**
   in [r_main.c](linuxdoom-1.10/r_main.c) walks the level's BSP tree
   ([r_bsp.c](linuxdoom-1.10/r_bsp.c)) front-to-back from the player's
   viewpoint, clipping and drawing wall segments, floor/ceiling "visplanes",
   and sprites into vertical screen columns — the classic technique that
   makes software-rendered DOOM fast on 1993 hardware.

## Supporting systems worth knowing

- **WAD files** ([w_wad.c](linuxdoom-1.10/w_wad.c)/[w_wad.h](linuxdoom-1.10/w_wad.h)):
  all game data (maps, textures, sprites, sounds) ships as named "lumps"
  inside a WAD archive, looked up by 8-character name (`W_CacheLumpName`) and
  cached in memory. There is no filesystem access at runtime beyond WAD
  files and config/savegames.
- **Zone memory** ([z_zone.c](linuxdoom-1.10/z_zone.c)/[z_zone.h](linuxdoom-1.10/z_zone.h)):
  DOOM's own heap allocator, purpose-built for the era's tiny RAM budgets.
  Every allocation carries a purge `tag` (`PU_STATIC`, `PU_LEVEL`, `PU_CACHE`,
  …); anything tagged `PU_CACHE`/`PU_PURGELEVEL`-or-above can be silently
  evicted under memory pressure and is expected to be reloaded/recomputed
  lazily (e.g. texture columns).
- **Fixed-point math** ([m_fixed.c](linuxdoom-1.10/m_fixed.c),
  [tables.c](linuxdoom-1.10/tables.c)): no FPU dependency — all 3D math uses
  16.16 fixed-point integers and precomputed sine/tangent lookup tables.
- **Networking** ([d_net.c](linuxdoom-1.10/d_net.c), [i_net.c](linuxdoom-1.10/i_net.c)):
  a deterministic lock-step model — every node runs an identical simulation
  from the same stream of per-player `ticcmd_t` inputs, rather than
  replicating world state, over plain UDP sockets (`-net <player> <host>...`).
  [ipx/](ipx) and [sersrc/](sersrc) are a separate, unrelated protocol: DOS-era
  external network drivers written for the never-released DOS `DOOM.EXE`.
  They are not referenced by `linuxdoom-1.10/Makefile` and play no part in
  this Linux build — see [docs/networking.md](docs/networking.md) for how the
  two compare.

## Going deeper

The [docs/](docs/) directory has a per-subsystem deep dive for each row of
the module table above — how the renderer actually projects a 3D view
without any matrix, how the game's two separate state machines relate, the
real network/IPC story, and more. Start at [docs/README.md](docs/README.md).

## A note from the author

[README.TXT](README.TXT) (John Carmack, 1997-12-23) is worth reading
directly — it calls out known design regrets (polar-coordinate clipping,
the movement/collision code, doing sight-checks separately from the BSP
render walk) and suggests project ideas, several of which (source ports,
higher resolutions, OpenGL renderers) became real community projects in the
years after this release.
