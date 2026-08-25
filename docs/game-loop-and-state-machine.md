# DOOM's Game Loop and State Machine

This is a line-level walkthrough of how linuxdoom-1.10 gets from `main()` to
pixels on screen, 35 times a second, forever. It covers the frame loop in
[d_main.c](../linuxdoom-1.10/d_main.c), the two orthogonal state machines
that drive it (`gamestate_t` — what's on screen — and `gameaction_t` — what
state-changing thing to do next), the `ticcmd_t` struct that is the single
unit of "player intent" for local play, demos, and networking alike, and how
demo recording/playback rides on top of the same deterministic simulation.
Networking protocol detail and the sound-server IPC live in
[networking.md](networking.md) and [sound.md](sound.md) respectively; this
document only goes as deep into those as the loop mechanics require.

## 1. Process entry

[i_main.c](../linuxdoom-1.10/i_main.c) is the entire platform entry point —
nothing but `main()`:

```c
int main(int argc, char** argv)
{
    myargc = argc;
    myargv = argv;
    D_DoomMain ();
    return 0;
}
```

(`i_main.c:34-45`) `D_DoomMain()` — in
[d_main.c:796](../linuxdoom-1.10/d_main.c) — never returns to `main()`; it
ends by calling `D_DoomLoop()`, which itself never returns. Everything the
engine does happens between those two calls.

Before the loop starts, `D_DoomMain` runs through a fixed setup sequence
(all still `d_main.c:796-1171`):

1. **`FindResponseFile()`** (`d_main.c:801`) — expands an `@file` argv into
   its contents, for command lines too long for the shell of the day.
2. **`IdentifyVersion()`** (`d_main.c:803`) — probes for `doom2.wad` /
   `doomu.wad` / `doom.wad` / `doom1.wad` / `plutonia.wad` / `tnt.wad` on
   disk (or `-shdev`/`-regdev`/`-comdev` dev-data overrides) to set
   `gamemode` (`shareware`/`registered`/`commercial`/`retail`/
   `indetermined`, `doomdef.h:38-47`) and queue the IWAD via `D_AddFile`.
3. Command-line parsing: `-nomonsters`, `-respawn`, `-fast`, `-devparm`,
   `-altdeath`/`-deathmatch`, `-turbo` (scales `forwardmove`/`sidemove`),
   `-file` (homebrew PWADs, sets `modifiedgame`), `-wart`/`-warp` (map
   select), `-playdemo`/`-timedemo` (queues the demo lump as a "wad" so
   `W_InitMultipleFiles` picks it up), `-skill`/`-episode` (`d_main.c:808-1008`).
4. Subsystem init, strictly in this order (`d_main.c:1010-1113`):
   `V_Init` (screen buffers) → `M_LoadDefaults` (`default.cfg`) →
   `Z_Init` (zone allocator) → `W_InitMultipleFiles` (load all queued WADs)
   → `M_Init` → `R_Init` (renderer, prints a `.` per init phase) → `P_Init`
   (play-sim tables) → `I_Init` (platform: video mode, joystick) →
   `D_CheckNetGame` (sets up `doomcom`/`netgame`, see
   [networking.md](networking.md)) → `S_Init` → `HU_Init` → `ST_Init`.
5. Dispatch on how the game was invoked (`d_main.c:1126-1170`): `-record`
   calls `G_RecordDemo`; `-playdemo`/`-timedemo` call `G_DeferedPlayDemo`/
   `G_TimeDemo` and then **call `D_DoomLoop()` directly and return early**
   — these are the only paths that don't fall through to the bottom;
   `-loadgame` calls `G_LoadGame`; otherwise, if `autostart` or `netgame`,
   `G_InitNew(startskill, startepisode, startmap)`; otherwise
   `D_StartTitle()` (the attract-mode title/demo cycle). Every path ends at
   the same `D_DoomLoop()` call at `d_main.c:1170`.

## 2. The frame loop: `D_DoomLoop`

`D_DoomLoop` (`d_main.c:354-407`) is short enough to quote almost whole.
Once-only setup: if `demorecording`, call `G_BeginRecording()`
(`d_main.c:356-357`); optionally open a `-debugfile`; then `I_InitGraphics()`
(`d_main.c:367`). Then:

```c
while (1)
{
    I_StartFrame ();

    if (singletics)
    {
        I_StartTic ();
        D_ProcessEvents ();
        G_BuildTiccmd (&netcmds[consoleplayer][maketic%BACKUPTICS]);
        if (advancedemo)
            D_DoAdvanceDemo ();
        M_Ticker ();
        G_Ticker ();
        gametic++;
        maketic++;
    }
    else
    {
        TryRunTics (); // will run at least one tic
    }

    S_UpdateSounds (players[consoleplayer].mo);
    D_Display ();
    // ...I_UpdateSound() / I_SubmitSound(), depending on SNDSERV/SNDINTR
}
```
(`d_main.c:369-406`)

`I_StartFrame()` is the per-frame hook into the platform layer (mouse
sampling setup, etc). `singletics` (declared `d_main.c:102`) is a debug flag
("cancel adaptiveness") that forces exactly one tic per displayed frame,
built and run synchronously in-line — notice it writes the freshly-built
`ticcmd_t` straight into `netcmds[consoleplayer][...]`, bypassing the
network layer entirely. `G_TimeDemo` (`g_game.c:1625`) turns this flag on so
a `-timedemo` benchmark run is frame-rate-independent of network pacing.

The normal, non-debug path is a single call to **`TryRunTics()`** in
[d_net.c:636](../linuxdoom-1.10/d_net.c). This is the crux of why the
simulation runs at a fixed 35 Hz (`TICRATE`, `doomdef.h:122`) no matter how
fast or slow the display loop spins:

- It measures `realtics`: how many `ticdup`-scaled real ticks
  (`I_GetTime()/ticdup`) elapsed since it was last called.
- It calls `NetUpdate()` (see below) to both push out the local player's
  newly-built commands and pull in whatever remote nodes have sent, then
  computes `availabletics = lowtic - gametic/ticdup`, where `lowtic` is the
  *lowest* tic count any connected node has reported.
- `counts` — the number of game tics to actually run *this call* — is
  `min(realtics(+1 slack), availabletics)`, clamped to at least 1
  (`d_net.c:648-677`). So a single call to `TryRunTics()` (i.e. a single
  displayed frame) can run **zero conceptually but never actually zero,
  one, or several** simulation tics: if the renderer briefly falls behind
  wall-clock time, the next frame's `TryRunTics()` call runs multiple
  `G_Ticker()`s back-to-back to catch up, and only the *last* one gets
  drawn by the `D_Display()` call that follows — intermediate tics are
  simulated but never rendered.
- Symmetrically, if `lowtic` (the slowest peer) hasn't caught up to what
  this node wants to run, `TryRunTics()` busy-waits in a loop calling
  `NetUpdate()`/`I_GetTime()` until either the peer catches up or ~20 real
  tics pass, at which point it gives up for this frame and just runs
  `M_Ticker()` (so the menu still responds) without advancing the game
  (`d_net.c:714-733`). This is the actual mechanism of network lock-step:
  no node's simulation is allowed to get more than a couple of tics ahead
  of the slowest node. Full packet format and resend logic are in
  [networking.md](networking.md); the only piece that belongs here is that
  it is this same `TryRunTics()` call, used identically in single-player
  and multiplayer, that decides tic count per frame.
- The actual per-tic work, run `counts` times (`d_net.c:736-766`), is
  `M_Ticker(); G_Ticker(); gametic++;` — i.e. `TryRunTics` does not know or
  care about game state; it just drives `G_Ticker()` (section 4) the right
  number of times and lets that function's internal `gamestate_t` switch
  decide what actually happens each tic.

After `TryRunTics()` returns, `D_DoomLoop` calls `S_UpdateSounds()` to
reposition sounds relative to the listener, then **`D_Display()`**
(`d_main.c:193-345`) to composite the frame:

- If `setsizeneeded`, calls `R_ExecuteSetViewSize()` and forces a full
  background redraw.
- If `gamestate != wipegamestate`, starts capturing a screen-wipe
  transition (`wipe_StartScreen`) — this is the melt effect you see
  whenever `gamestate` changes (e.g. leaving `GS_LEVEL` for
  `GS_INTERMISSION`).
- A `switch (gamestate)` does the *buffered* drawing for whichever screen
  owns the frame: `AM_Drawer`/`ST_Drawer` for `GS_LEVEL`, `WI_Drawer` for
  `GS_INTERMISSION`, `F_Drawer` for `GS_FINALE`, `D_PageDrawer` for
  `GS_DEMOSCREEN` (`d_main.c:235-261` — see section 3 for what owns each
  state).
- `I_UpdateNoBlit()` flushes the buffered draw, then, for `GS_LEVEL` only
  and only if the automap isn't active, `R_RenderPlayerView()` draws the
  3D view directly (this is the one piece of drawing *not* buffered through
  the `switch` above), followed by `HU_Drawer()` for on-screen text.
- Border/palette bookkeeping, the pause-icon overlay, then `M_Drawer()`
  (menu is drawn over everything, even during a level) and `NetUpdate()`
  again — `D_Display` calls `NetUpdate()` a second time
  (`d_main.c:316`), separately from the one inside `TryRunTics()`, purely
  to flush any ticcmd/ack traffic accumulated while drawing.
- Finally: if no wipe is pending, `I_FinishUpdate()` (page flip / blit) and
  return. If a wipe *is* pending, it runs a **separate blocking sub-loop**
  (`d_main.c:331-344`) that repeatedly calls `wipe_ScreenWipe`,
  `I_UpdateNoBlit`, `M_Drawer`, `I_FinishUpdate` until the melt finishes —
  note this sub-loop never calls `G_Ticker()`, so the simulation is frozen
  for the visual duration of a wipe.

## 3. `gamestate_t` — what's on screen

```c
typedef enum
{
    GS_LEVEL,
    GS_INTERMISSION,
    GS_FINALE,
    GS_DEMOSCREEN
} gamestate_t;
```
(`doomdef.h:127-133`)

`gamestate` (defined `g_game.c:98`, declared `extern` in
`doomstat.h:193`) is read by both `D_Display` (which draws) and
`G_Ticker` (which ticks). The per-tic dispatch, confirmed directly in
`G_Ticker`'s own `switch (gamestate)` (`g_game.c:727-747`):

| `gamestate_t` value | Ticker (per tic, in `G_Ticker`) | Drawer (per frame, in `D_Display`) | Owning subsystem |
|---|---|---|---|
| `GS_LEVEL` | `P_Ticker()` (also `ST_Ticker`, `AM_Ticker`, `HU_Ticker`) | `R_RenderPlayerView` + `ST_Drawer`/`AM_Drawer`/`HU_Drawer` | Play simulation — [p_tick.c](../linuxdoom-1.10/p_tick.c) walks the thinker list |
| `GS_INTERMISSION` | `WI_Ticker()` | `WI_Drawer()` | Intermission stats screen — [wi_stuff.c](../linuxdoom-1.10/wi_stuff.c) |
| `GS_FINALE` | `F_Ticker()` | `F_Drawer()` | End-of-episode text/cast/bunny screens — [f_finale.c](../linuxdoom-1.10/f_finale.c) |
| `GS_DEMOSCREEN` | `D_PageTicker()` | `D_PageDrawer()` | Title/credits/attract-demo cycle — lives in [d_main.c](../linuxdoom-1.10/d_main.c) itself, not a dedicated module |

`D_PageTicker`/`D_PageDrawer` (`d_main.c:423-437`) are the odd ones out:
unlike the other three states, this one has no dedicated `d__`-prefixed
module — it's a few lines in `d_main.c` that count down `pagetic` and blit
whatever `pagename` lump is current (`TITLEPIC`, `CREDIT`, `HELP2`), driven
by the `demosequence` counter in `D_AdvanceDemo`/`D_DoAdvanceDemo`
(`d_main.c:444-518`), which is also what launches attract-mode demo
playback (`G_DeferedPlayDemo("demo1")` etc.) between title-screen pages.

`gamestate_t` is deliberately orthogonal to `gameaction_t` (next section):
it answers "which screen/subsystem currently owns ticking and drawing", not
"what state-changing thing should happen." A related variable,
`wipegamestate` (`doomstat.h:253`, initialized to `GS_DEMOSCREEN` at
`d_main.c:188`), exists purely so `D_Display` can detect a `gamestate`
transition and trigger the wipe animation; setting it to `-1` forces a wipe
on the next draw regardless (used after a view-size change, `g_game.c:473`).

## 4. `gameaction_t` — the actual state-transition mechanism

```c
typedef enum
{
    ga_nothing,
    ga_loadlevel,
    ga_newgame,
    ga_loadgame,
    ga_savegame,
    ga_playdemo,
    ga_completed,
    ga_victory,
    ga_worlddone,
    ga_screenshot
} gameaction_t;
```
(`d_event.h:53-65`)

`gameaction` (`extern gameaction_t gameaction`, `d_event.h:114`; defined
`g_game.c:97`) is DOOM's actual finite-state-machine transition trigger.
Nothing sets `gamestate` directly except the `G_Do*` handlers this variable
dispatches to. `G_Ticker()` (`g_game.c:605-748`) processes it once per tic,
*before* anything else:

```c
while (gameaction != ga_nothing)
{
    switch (gameaction)
    {
      case ga_loadlevel:  G_DoLoadLevel (); break;
      case ga_newgame:    G_DoNewGame ();   break;
      case ga_loadgame:   G_DoLoadGame ();  break;
      case ga_savegame:   G_DoSaveGame ();  break;
      case ga_playdemo:   G_DoPlayDemo ();  break;
      case ga_completed:  G_DoCompleted (); break;
      case ga_victory:    F_StartFinale (); break;
      case ga_worlddone:  G_DoWorldDone (); break;
      case ga_screenshot: M_ScreenShot (); gameaction = ga_nothing; break;
      case ga_nothing:    break;
    }
}
```
(`g_game.c:617-652`)

Each `G_Do*` handler is responsible for setting `gameaction` back to
`ga_nothing` itself once it's done (e.g. `G_DoLoadLevel` at
`g_game.c:487`, `G_DoCompleted` at `g_game.c:1024`) — the `while` loop
exists because a handler is allowed to immediately chain into another
action rather than clear it (`G_DoWorldDone` sets `gamestate = GS_LEVEL`
and calls `G_DoLoadLevel()` directly, `g_game.c:1172-1179`).

One discrepancy worth flagging: `g_game.c:92` forward-declares
`void G_DoVictory (void);`, matching the naming pattern of the other
handlers, but **no such function is ever defined**. The `ga_victory` case
calls `F_StartFinale()` (from [f_finale.c](../linuxdoom-1.10/f_finale.c))
directly instead — the declaration is dead code left over from a refactor.

The setters that arm each action, all just assignments to `gameaction`
(plus, usually, some out-of-band parameters the handler will read): 
`G_DeferedInitNew`/`G_DoNewGame` (`g_game.c:1332-1358`, menu "New Game"),
`G_InitNew` (`g_game.c:1364`, called directly by `D_DoomMain` for
`-warp`/autostart and recursively by the new-game/load-game/demo paths —
it does the actual `G_DoLoadLevel()` call at the end, `g_game.c:1481`),
`G_LoadGame`/`G_DoLoadGame` (`g_game.c:1192-1252`, reads the `.dsg`
savegame header and calls `P_UnArchive*`), `G_SaveGame`/`G_DoSaveGame`
(`g_game.c:1260-1320`, note `G_SaveGame` only sets `sendsave = true` — the
actual `gameaction = ga_savegame` is armed a tic later, inside
`G_Ticker`'s special-button handling at `g_game.c:714-720`, once the save
request has round-tripped through a `ticcmd_t`'s `BT_SPECIAL`/
`BTS_SAVEGAME` buttons — see section 5), `G_ExitLevel`/`G_SecretExitLevel`
→ `ga_completed` (`g_game.c:1002-1018`), `G_WorldDone` → `ga_worlddone`
(`g_game.c:1147-1170`, also directly calls `F_StartFinale()` for
episode-ending maps in DOOM II), and `G_DeferedPlayDemo`/`G_TimeDemo` →
`ga_playdemo` (section 6). `G_DoReborn` (`g_game.c:924-967`) is handled
separately, *before* the `gameaction` loop, once per tic, for any player
whose `playerstate` is `PST_REBORN` (`d_player.h:60`) — in single player it
simply sets `gameaction = ga_loadlevel` to reload the map from scratch;
in a netgame it respawns the player in place instead.

## 5. `ticcmd_t` — the unit of player intent

```c
typedef struct
{
    char    forwardmove;   // *2048 for move
    char    sidemove;      // *2048 for move
    short   angleturn;     // <<16 for angle delta
    short   consistancy;   // checks for net game
    byte    chatchar;
    byte    buttons;
} ticcmd_t;
```
(`d_ticcmd.h:36-44`)

This is the *only* thing that crosses the local-input/demo/network
boundary — six fields, sampled once per tic. `forwardmove`/`sidemove` are
movement deltas, `angleturn` a turn delta, `buttons` packs the attack/use
buttons plus a weapon-change request and, via the `BT_SPECIAL` flag, two
"not really buttons" meta-actions — pause (`BTS_PAUSE`) and save-game
(`BTS_SAVEGAME`, with the save slot packed into the same byte,
`d_event.h:72-100`). `chatchar` carries one queued chat keystroke.
`consistancy` is not player intent at all — it's a checksum-like value
(actually the local player's `mo->x`, or `rndindex` if no map object yet)
that every node exchanges so a netgame can detect simulation divergence:
`G_Ticker` compares the incoming `cmd->consistancy` against its own
recorded `consistancy[i][buf]` and calls `I_Error("consistency failure...")`
on mismatch (`g_game.c:681-693`) — this is DOOM's only runtime check that
the lock-step assumption (section 6) is holding.

Three call sites build/populate a `ticcmd_t`, and `G_Ticker` doesn't care
which one fed it:

1. **`G_BuildTiccmd(ticcmd_t* cmd)`** (`g_game.c:237-437`) — live input.
   Starts from `I_BaseTiccmd()` (a platform hook, normally empty), then
   folds in `gamekeydown[]`/mouse/joystick state accumulated by
   `G_Responder` (`g_game.c:504-597`, itself fed by `D_ProcessEvents` in
   `d_main.c:161-177`) into forward/side/turn deltas and button bits,
   plus any pending `sendpause`/`sendsave` special-button requests.
   Called once per tic from inside `NetUpdate()` (`d_net.c:408`, into
   `localcmds[maketic%BACKUPTICS]`) — or, in the `singletics` debug path,
   directly from `D_DoomLoop` into `netcmds[consoleplayer][...]`
   (`d_main.c:379`).
2. **`G_ReadDemoTiccmd(ticcmd_t* cmd)`** (`g_game.c:1491-1503`) — demo
   playback. Reads four raw bytes straight from the demo lump buffer
   (`forwardmove`, `sidemove`, `angleturn` high byte, `buttons`) with no
   `consistancy`/`chatchar`.
3. **The network layer** — `GetPackets()` in
   [d_net.c:261-358](../linuxdoom-1.10/d_net.c) unpacks received UDP
   payloads into `netcmds[netconsole][...]` for remote players; see
   [networking.md](networking.md) for the packet format.

In `G_Ticker` (`g_game.c:654-695`), every player's `cmd` is first `memcpy`'d
from `netcmds[i][buf]` — including the *local* console player, whose own
freshly-built command loops back through `netbuffer`/`HSendPacket`'s
`node == 0` "rebound" path (`d_net.c:149-154`) even in single-player, so
the exact same code populates `players[i].cmd` regardless of player. Only
*after* that copy does `G_Ticker` conditionally call
`G_ReadDemoTiccmd(cmd)` if `demoplayback`, overwriting it with recorded
input, or `G_WriteDemoTiccmd(cmd)` if `demorecording`, appending it to the
recording (`g_game.c:666-669`) — i.e. demo playback and live network play
share the exact same downstream code path from that point on; only the
*source* of the six bytes differs.

## 6. Demo recording and playback as a state-machine mode

A demo is nothing more than a recorded stream of `ticcmd_t`s replayed
through the identical `G_Ticker`/`P_Ticker` simulation code — this only
works because that simulation is fully deterministic.

**Recording:** `G_RecordDemo(name)` (`g_game.c:1530-1546`) allocates a
`Z_Malloc`'d buffer (`0x20000` bytes by default, `-maxdemo` overrides) and
sets `demorecording = true`. `G_BeginRecording()` (`g_game.c:1549-1567`) —
called once, from the very top of `D_DoomLoop` before the `while(1)` even
starts (`d_main.c:356-357`) — writes a small header: `VERSION`,
`gameskill`, `gameepisode`, `gamemap`, `deathmatch`, `respawnparm`,
`fastparm`, `nomonsters`, `consoleplayer`, then one byte per
`playeringame[]` slot. Every tic thereafter, `G_WriteDemoTiccmd`
(`g_game.c:1506-1523`) appends 4 packed bytes (`forwardmove`, `sidemove`,
`angleturn>>8`, `buttons` — deliberately dropping `consistancy`/`chatchar`)
and then immediately calls `G_ReadDemoTiccmd(cmd)` on what it just wrote
"to make SURE it is exactly the same" (`g_game.c:1522`) — recording
round-trips the command through the same lossy 4-byte encoding a played-
back demo will read, so a recording session and a subsequent playback of
that same file see bit-identical input.

**Playback:** `G_DeferedPlayDemo(name)` just stashes the name and sets
`gameaction = ga_playdemo` (`g_game.c:1576-1580`); `G_TimeDemo(name)` does
the same but additionally forces `singletics = true` and
`timingdemo = true` for a synchronous, unthrottled benchmark run
(`g_game.c:1625-1634`). `G_DoPlayDemo()` (`g_game.c:1582-1620`) is the
`gameaction` handler: it `W_CacheLumpName`s the demo lump, validates the
leading `VERSION` byte, reads back the same header fields
`G_BeginRecording` wrote, calls `G_InitNew()` (with `precache` temporarily
disabled for a faster level load), then sets `demoplayback = true` and
`usergame = false`. From that tic on, `G_Ticker`'s
`if (demoplayback) G_ReadDemoTiccmd(cmd)` (`g_game.c:666-667`) means every
player's `ticcmd_t` comes from the demo bytes rather than input or network
packets, while every other line of `G_Ticker`/`P_Ticker` runs unmodified.
Demo end is a sentinel byte, `DEMOMARKER` (`0x80`, `g_game.c:1488`): when
`G_ReadDemoTiccmd` sees it instead of a valid command, it calls
`G_CheckDemoStatus()` (`g_game.c:1647-1687`), which for ordinary playback
clears the demo flags and calls `D_AdvanceDemo()` to resume the title-
screen cycle (section 3), or, for `-playdemo`'s `singledemo` mode, calls
`I_Quit()` outright.

None of this would produce a watchable, exactly-reproduced demo if the
simulation weren't deterministic: no wall-clock reads inside `P_Ticker`,
no floating point (fixed-point math throughout, per
[CODEBASE.md](../CODEBASE.md)), and `M_ClearRandom()` (`g_game.c:1414`,
called from `G_InitNew`) resets the `m_random.c` lookup-table RNG to a
fixed index rather than a time-based seed. That same determinism is the
precondition for the lock-step netcode in section 2: a network node is
really just playing back (and simultaneously recording) a live multi-
source `ticcmd_t` stream instead of a file. `demoplayback` and
`demorecording` are ordinary `boolean`s (`doomstat.h:183-184`) — they gate
behavior in exactly the two places above and in `G_Responder`, where any
key during `demoplayback` pops up the menu to interrupt it
(`g_game.c:520-533`).

## 7. External processes

Everything above happens inside one process talking to itself — DOOM's
subsystems ("modules") are linked into a single binary and communicate
through the plain C globals in [doomstat.h](../linuxdoom-1.10/doomstat.h),
not IPC. There are exactly two places this Linux build hands work to a
*separate* process. First, audio: `i_sound.c` `popen()`s a helper binary
(`i_sound.c:754`) and talks to it over a pipe rather than mixing samples
in-process, because in-process mixing was unreliable at the time — see
[sound.md](sound.md) for the wire protocol. Second, historically: the DOS
version this Linux tree was ported from used external `IPXNET`/`SERSETUP`
driver processes for LAN and serial play (kept in this repo as
[ipx/](../ipx) and [sersrc/](../sersrc) for reference). This Linux build's
actual networking code, `i_net.c`, does **not** use either — it opens a
plain UDP socket directly (`socket(PF_INET, SOCK_DGRAM, ...)`,
`i_net.c:90-97`) with no external driver process involved. Full story in
[networking.md](networking.md).
