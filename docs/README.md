# DOOM Engine — Subsystem Deep Dives

Start with [../CODEBASE.md](../CODEBASE.md) for the overall map of the
repository and the module-prefix table. The documents in this directory each
take one subsystem from that table and go deep — real function names, real
struct fields, `file.c:line` citations verified against the actual
`linuxdoom-1.10` source rather than general DOOM-engine folklore. Where a
source claim couldn't be fully confirmed (usually because the DOS `DOOM.EXE`
side of something was never released), the doc says so explicitly instead of
guessing.

| Doc | Covers | Read this if you're asking... |
|---|---|---|
| [rendering.md](rendering.md) | The software 3D renderer: BSP traversal, wall/floor/sprite drawing, the fixed-point/angle-table math that stands in for a view/projection matrix. | "How does DOOM render 3D with no matrices and no FPU?" |
| [game-loop-and-state-machine.md](game-loop-and-state-machine.md) | `main()` → `D_DoomLoop`, the two orthogonal state machines (`gamestate_t` = what's on screen, `gameaction_t` = what to do next tic), `ticcmd_t`, demo record/playback. | "How does the top-level game loop and state machine work?" |
| [play-simulation.md](play-simulation.md) | The `p_*` world simulation: the thinker list, the per-actor `state_t` FSM (distinct from `gamestate_t`), AI, collision, level specials (doors/plats/lights), level loading, save games. | "How do monsters/doors/platforms actually update each tic?" |
| [networking.md](networking.md) | The two unrelated network stacks in this repo: the real Linux UDP lock-step transport this build actually uses, vs. the DOS-era external-driver protocol in `ipx/`/`sersrc/` that it doesn't. | "How does multiplayer work, and what are `ipx/`/`sersrc/` for?" |
| [sound.md](sound.md) | The compile-time choice between in-process OSS mixing and an external `sndserv` process, and the exact one-way pipe/text protocol between them. | "How does the game talk to the separate sound server?" |
| [resources-and-memory.md](resources-and-memory.md) | The WAD lump format and multi-WAD (IWAD+PWAD) loading, and the custom zone allocator with purge-tag-based caching/eviction. | "How are game assets loaded, and how does DOOM manage memory?" |
| [ui-flow.md](ui-flow.md) | How the menu, status bar, HUD messages, automap, intermission screen, and finale/wipe transition are composited into one frame each tic. | "How do the menu/HUD/automap/intermission screens fit together?" |

## Reading order

There's no required order, but if you want the full picture start-to-finish:
[game-loop-and-state-machine.md](game-loop-and-state-machine.md) first (the
spine everything else hangs off), then
[play-simulation.md](play-simulation.md) and
[rendering.md](rendering.md) (the two halves of "what happens each tic":
update the world, then draw it), then
[resources-and-memory.md](resources-and-memory.md) (what all of the above
loads its data from), then [networking.md](networking.md) and
[sound.md](sound.md) (the external-process/IPC edges of the engine), and
[ui-flow.md](ui-flow.md) last (the layer drawn on top of everything else).

## A note on scope

Every doc here was researched independently against this exact 1997 source
release — not a modern source port, not generic "how DOOM works" writeups.
A few interesting, source-verified findings came out of that along the way,
called out in their respective docs: a forward-declared but never-defined
`G_DoVictory`, a packet checksum that's stubbed to always return `0` on this
Linux build (making `consistancy` the only live desync check), a typo'd
`#ifndef SNDSRV` guard that silently always compiles in, and `I_SoundIsPlaying`'s
handle-vs-`gametic` comparison that stops working within seconds of startup.
