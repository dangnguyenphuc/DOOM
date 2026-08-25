# DOOM's UI, HUD, and Screen-Flow Layer

This covers everything that ends up on screen *around* (and sometimes
instead of) the 3D view: the menu (`m_`), status bar (`st_`), heads-up chat
and pickup messages (`hu_`), automap overlay (`am_`), intermission stats
screen and end-of-episode finale (`wi_`/`f_`), and the screen-melt
transition between them (`f_wipe.c`). All of it is composited by one
function, `D_Display` in [d_main.c](../linuxdoom-1.10/d_main.c), each of
DOOM's 35 game tics. The `gamestate_t` state machine and per-tic `Ticker`
dispatch that runs alongside this drawing are covered in more depth in
[game-loop-and-state-machine.md](game-loop-and-state-machine.md); this
document stays on the drawing/compositing side and on each UI subsystem's
own internals.

## 1. One framebuffer, one draw order: `D_Display`

Everything described in this document ends up in the same place: a
320x200, 8-bit paletted buffer. `V_Init` (`v_video.c:482-493`) allocates
four such buffers back-to-back (`screens[0..3]`, `SCREENWIDTH*SCREENHEIGHT`
bytes each) — `screens[0]` is the one actually shown; `screens[1]` is a
spare; `screens[2]`/`screens[3]` exist purely to hold before/after
snapshots for the wipe effect (section 3). Every subsystem below draws by
writing bytes (palette indices) into `screens[0]` through
[v_video.c](../linuxdoom-1.10/v_video.c) helpers (`V_DrawPatch`,
`V_CopyRect`, ...) or, in the automap's case, by poking a raw pixel array
directly.

`D_Display` (`d_main.c:193-345`) runs once per call to `D_DoomLoop`
(`d_main.c:395`), after the tic(s) for that frame have already run. Read in
source order, it does the following, every single frame:

1. **View-size change** (`d_main.c:215-220`): if `setsizeneeded`,
   `R_ExecuteSetViewSize()` runs and `oldgamestate` is reset to `-1` to
   force a full background redraw.
2. **Wipe snapshot** (`d_main.c:222-229`): if `gamestate != wipegamestate`,
   this frame is a state transition — `wipe_StartScreen()` copies the
   *currently displayed* frame into `screens[2]` before anything new is
   drawn, and `wipe` is set `true` for later.
3. **Erase old HUD text** (`d_main.c:231-232`): if `GS_LEVEL` and a tic has
   actually run, `HU_Erase()` blanks out the previous frame's chat/message
   lines and map-title line so they don't smear.
4. **Buffered drawing, by `gamestate`** (`d_main.c:235-261`, the source's
   own comment is "do buffered drawing"):
   - `GS_LEVEL`: if `automapactive`, `AM_Drawer()` draws the automap into
     the view-window pixels; either way, `ST_Drawer(viewheight==200,
     redrawsbar)` draws the status bar (`redrawsbar` is forced when a wipe
     is happening, when the view just changed out of full-screen, or when
     the help screen was just dismissed).
   - `GS_INTERMISSION`: `WI_Drawer()`.
   - `GS_FINALE`: `F_Drawer()`.
   - `GS_DEMOSCREEN`: `D_PageDrawer()` (see below).

   Note what's *not* here: the normal 3D view. The automap and status bar
   are "buffered" (drawn to the off-screen composition that's about to be
   blitted); the first-person view is not drawn in this switch at all.
5. **Flush buffered drawing** (`d_main.c:264`): `I_UpdateNoBlit()` — the
   source's comment is literally "draw buffered stuff to screen".
6. **3D view, drawn directly** (`d_main.c:267-268`): only now, and only if
   `GS_LEVEL && !automapactive`, does `R_RenderPlayerView(&players[displayplayer])`
   run — the source's comment calls this "draw the view directly", i.e. the
   BSP/column renderer writes straight into `screens[0]`'s view window
   rather than going through the buffered path. This is also why the
   automap and the 3D view are mutually exclusive per frame: whichever one
   ran in step 4/6 owns the same screen rectangle.
7. **HUD messages** (`d_main.c:270-271`): if `GS_LEVEL` and ticking,
   `HU_Drawer()` draws the pickup/chat message widget and (only while
   `automapactive`) the map-title line — on top of whatever step 4/6 just
   put down.
8. **Border/palette housekeeping** (`d_main.c:274-295`): `I_SetPalette` on
   a genuine `gamestate` change (e.g. leaving a menu-tinted palette);
   `R_FillBackScreen()` the first frame back in `GS_LEVEL`; and
   `R_DrawViewBorder()` for a few frames after the view shrinks (status-bar
   screen sizes below full 320-wide) or right after the menu closes, to
   erase leftover menu pixels around a shrunk view.
9. **Pause pic** (`d_main.c:303-311`): if `paused`, `M_PAUSE` is blitted
   directly, centered over the view window (or at `y=4` if the automap is
   up).
10. **Menu, unconditionally last** (`d_main.c:315`): `M_Drawer()` — the
    source's own comment: *"menu is drawn even on top of everything"*. It
    runs regardless of `gamestate`, after the pause pic, after HUD text,
    after the 3D view/automap/intermission/finale.
11. `NetUpdate()` (`d_main.c:316`) — unrelated to drawing, flushes
    accumulated network output; included here only because it happens
    between the menu draw and the final blit.
12. **Present, or wipe** (`d_main.c:319-344`): if this wasn't a state
    transition, `I_FinishUpdate()` blits/flips and the frame is done. If it
    *was* a transition (`wipe == true`), see section 3 — the just-composited
    frame is snapshotted into `screens[3]` and a melt animation plays
    between it and the `screens[2]` snapshot from step 2, redrawing
    `M_Drawer()` on top of every intermediate wipe frame too
    (`d_main.c:342`, same "even on top of" comment repeated).

So the effective back-to-front layering for a normal in-level frame is:
**3D view (or automap, mutually exclusive) → status bar → HUD
messages → view border → pause pic → menu**, all gated by the single
`gamestate` switch plus the standalone `automapactive`/`paused`/`menuactive`
flags — there is no generic "UI layer stack"; it's this one fixed sequence
of `if`s.

`D_ProcessEvents` (`d_main.c:161-177`) runs the mirror-image chain for
*input*, before ticking: every queued event is offered to `M_Responder`
first — if the menu claims it, `G_Responder` never sees it at all
(`d_main.c:173-175`). Inside `G_Responder` (`g_game.c:535-556`), a
`GS_LEVEL` event is then offered to `HU_Responder` (chat), then
`ST_Responder`, then `AM_Responder`, in that order, before falling through
to normal movement/action key handling; a `GS_FINALE` event instead goes to
`F_Responder` (cast-call skip).

### The demo/title screen: `D_PageTicker`/`D_PageDrawer`

`GS_DEMOSCREEN` has no dedicated module. `D_PageDrawer` (`d_main.c:434-437`)
is one line — `V_DrawPatch(0,0,0, W_CacheLumpName(pagename, PU_CACHE))` —
blitting whatever `pagename` (`TITLEPIC`/`CREDIT`/`HELP2`) is currently
set. `D_PageTicker` (`d_main.c:423-427`) just counts `pagetic` down to zero
and calls `D_AdvanceDemo()`, which cycles `pagename` and eventually kicks
off attract-mode demo playback (`d_main.c:474-507`). Full state-machine
detail is in
[game-loop-and-state-machine.md](game-loop-and-state-machine.md#3-gamestate_t--whats-on-screen).

## 2. Each subsystem

### Menu — `m_menu.c`

State lives in one global pointer, `currentMenu` (`m_menu.c:178`), into a
tree of static `menu_t` structs:

```c
typedef struct menu_s
{
    short          numitems;
    struct menu_s* prevMenu;   // previous menu
    menuitem_t*    menuitems;
    void           (*routine)();  // draw routine
    short          x, y;
    short          lastOn;     // last item user was on
} menu_t;
```
(`m_menu.c:158-167`; `menuitem_t` — `status`/`name`/`routine`/`alphaKey` —
at `m_menu.c:140-154`.) Selecting an item calls its `routine(choice)`
function pointer, which either mutates state directly (e.g.
`M_SizeDisplay`) or calls `M_SetupNextMenu(&someDef)` (`m_menu.c:1824-1828`)
to swap `currentMenu`/`itemOn` — so the "menu screens" are really just a
handful of statically-allocated `menu_t` nodes linked by `prevMenu`
back-pointers, walked like a tiny tree rather than a pushed/popped stack.

Entry points are exactly the names the task expects: `M_Responder`
(`m_menu.c:1349`) is tried on every input event before the game gets it
(`d_main.c:173-174`); `M_Ticker` (`m_menu.c:1834-1841`) does nothing but
flip `whichSkull` every 8 tics for the blinking cursor; `M_Drawer`
(`m_menu.c:1740-1805`) is called unconditionally from `D_Display`
(`d_main.c:315`), and — after handling a centered Y/N `messageToPrint`
popup used for save-overwrite/quit confirmations (`m_menu.c:1753-1779`) —
walks `currentMenu->menuitems[]`, calling the menu's own `routine()` for
any custom background art, blitting each item's named patch, then drawing
the skull cursor patch at `itemOn*LINEHEIGHT` (`m_menu.c:1784-1804`).
`menuactive` (`m_menu.c:126`) is the single flag `D_Display`'s border logic
and other subsystems check to know the menu is up.

### Status bar — `st_stuff.c` + `st_lib.c`

`ST_Ticker` (`st_stuff.c:988-996`) runs once per tic and calls
`ST_updateWidgets` (`st_stuff.c:924-986`) — this doesn't draw anything, it
just refreshes the *source values* the widgets will read: redirecting
`w_ready`'s ammo pointer if the readied weapon changed, rebuilding the
3-slot `keyboxes[]` array from `plyr->cards[]`, recomputing frag totals in
deathmatch, and calling `ST_updateFaceWidget`. `ST_Drawer(fullscreen,
refresh)` (`st_stuff.c:1108-1122`) is the frame-side entry point called
from `D_Display`; it sets `st_statusbaron = !fullscreen || automapactive`,
runs `ST_doPaletteStuff` (picks a red/gold `PLAYPAL` palette range from
`plyr->damagecount`/`bonuscount`/radiation-suit powerup and calls
`I_SetPalette` only when it changes, `st_stuff.c:1000-1052`), then either a
full `ST_doRefresh` (background blit + every widget redrawn,
`st_stuff.c:1089-1100`) or an incremental `ST_diffDraw` that lets each
widget's own dirty check decide whether to touch the framebuffer
(`st_stuff.c:1102-1106`).

**Widget abstraction (`st_lib.c`).** Four small structs share one pattern —
a `boolean* on` gate, an "did the value change?" check, and a pointer bound
straight into game state at creation time instead of being pushed a value
each tic:

- `st_number_t` — right-justified digit strip from font patches
  (`STlib_drawNum`, `st_lib.c:90-148`), with a dedicated `STTMINUS` patch
  for the "your ammo went negative" cheat/debug case.
- `st_percent_t` — literally an `st_number_t` plus a `%` patch;
  `STlib_initPercent` just calls `STlib_initNum` internally
  (`st_lib.c:163-174`).
- `st_multicon_t` — an index into an array of patches. `ST_createWidgets`
  (`st_stuff.c:1282-1436`) wires the ready-weapon/keycard icons *and* the
  face/mugshot through this exact same call, `STlib_initMultIcon`
  (e.g. `w_faces` at `st_stuff.c:1336-1341`, `w_keyboxes[]` at
  `st_stuff.c:1352-1357`) — the mugshot is just another multi-icon widget.
- `st_binicon_t` — simple on/off icon (used for the arms-background plate).

All of them are bound directly to `player_t` fields, e.g.
`STlib_initNum(&w_ready, ST_AMMOX, ST_AMMOY, tallnum,
&plyr->ammo[weaponinfo[plyr->readyweapon].ammo], &st_statusbaron,
ST_AMMOWIDTH)` (`st_stuff.c:1288-1294`) — the widget holds a pointer into
live player state, not a copy.

One implementation detail worth calling out: the face itself
(`ST_updateFaceWidget`, `st_stuff.c:752-923`) is a small priority ladder
(0 low to 9 high) that picks among dead/evil-grin/pain/ouch/god-mode/normal
faces each tic by comparing `plyr->health` against the previous tic's
`st_oldhealth` and checking `bonuscount`/`damagecount`/`attacker` — and the
winning face index is fed into the *same* `st_multicon_t` machinery used
for ammo icons, not a special-cased draw path.

### Heads-up messages — `hu_stuff.c` + `hu_lib.c`

`HU_Start` (`hu_stuff.c:419-484`) builds three widgets, gated by
`headsupactive`:

- `w_message` — an `hu_stext_t` (scrolling multi-line text window, the
  pickup/obituary/cheat-message log).
- `w_chat` — an `hu_itext_t` (editable input-text line, used for netgame
  chat).
- `w_title` — a plain `hu_textline_t` holding the map name, only ever drawn
  while `automapactive` is true.

`HU_Ticker` (`hu_stuff.c:505-578`) pushes a fresh `plyr->message` into the
scrolling widget via `HUlib_addMessageToSText`, counts `message_counter`
down from `HU_MSGTIMEOUT` (`4*TICRATE`, `hu_stuff.h:44`) to clear it, and —
in a netgame — feeds each other player's incoming `cmd.chatchar` bytes
through `HUlib_keyInIText` into a per-sender input buffer, flushing to the
message log on Enter. `HU_Drawer`/`HU_Erase` (`hu_stuff.c:486-503`) are
called every `GS_LEVEL` frame from `D_Display`, after the 3D view/automap
has already been rendered (`d_main.c:270-271`), so messages sit visually in
front of the world.

`hu_lib.c`'s three struct types build on each other the same way `st_lib.c`'s
do: `hu_textline_t` (one line of chars plus a `needsupdate` dirty flag,
`hu_lib.h:45-59`) is the base type; `hu_stext_t` is a fixed-size ring of
`HU_MAXLINES` of them (`hu_lib.h:65-75`); `hu_itext_t` wraps one more,
adding a left margin `lm` past which backspace refuses to delete
(`hu_lib.h:81-92`) — that margin is what stops a chat line from eating its
own "player: " prefix.

### Automap — `am_map.c`

`automapactive` (`am_map.c:221`) is toggled from *inside* `AM_Responder`
itself, not from `G_Responder`'s switch: when the map isn't active, an
`AM_STARTKEY` keydown calls `AM_Start()` directly (`am_map.c:625-632`); an
`AM_ENDKEY` while active calls `AM_Stop()` (`am_map.c:665-669`).
`G_Responder` merely forwards any event `HU_Responder`/`ST_Responder`
didn't claim into `AM_Responder` (`g_game.c:548`). `AM_Start`/`AM_Stop`
(`am_map.c:573-587` / `560-568`) load/unload the map's HUD-style number
patches and flip the flag; `AM_LevelInit` (`am_map.c:537-559`) computes the
level's map-space bounding box from the level's vertex data once per level.
`AM_Ticker` (`am_map.c:805-831`) applies queued pan/zoom deltas and follows
the player when `followplayer` is set; `AM_Drawer` (`am_map.c:1332-1349`,
only reached from `D_Display` when `GS_LEVEL && automapactive`) clears its
own pixel region and draws grid, walls, players, cheat-only things, a
crosshair, and player-placed marks.

The interesting fact here is structural: **the automap is a completely
separate renderer from `r_*.c`** — no BSP walk, no visplanes, no
perspective. `AM_drawWalls` (`am_map.c:1117-1165`, whose own comment reads
*"Determines visible lines, draws them. This is LineDef based, not
LineSeg based."*) just loops every entry in the level's `lines[]` array —
the same linedef table `p_setup.c` loaded from the WAD — and color-codes
each one from its flags/sector heights (secret doors, teleporters,
floor/ceiling-height differences). Each line goes through
`AM_drawMline`→`AM_drawFline` (`am_map.c:1056-1063`, `978-1041`), whose own
comment calls it *"Classic Bresenham"* — a textbook integer Bresenham
line-rasterizer that `PUTDOT`s directly into the map's pixel buffer
(`#define PUTDOT(xx,yy,cc) fb[(yy)*f_w+(xx)]=(cc)`, `am_map.c:1004`), with
map-to-screen conversion done by two fixed-point scale factors,
`scale_mtof`/`scale_ftom` via the `MTOF`/`FTOM` macros (`am_map.c:119-120`)
— simple 2D scaling, not the 3D projection math in `r_main.c`.

### Intermission screen — `wi_stuff.c`

Entered from `G_DoCompleted` (`g_game.c:1133-1140`), which sets
`gamestate = GS_INTERMISSION`, clears `viewactive`/`automapactive`, and
calls `WI_Start(&wminfo)` with a snapshot of the finishing level's stats.
`WI_Start` (`wi_stuff.c:1838-1850`) picks
`WI_initDeathmatchStats`/`WI_initNetgameStats`/`WI_initStats` depending on
`deathmatch`/`netgame`.

Independent of `gamestate`, the intermission runs its **own** three-state
machine (`stateenum_t`: `StatCount`, `ShowNextLoc`, `NoState`,
`wi_stuff.c:310`); `WI_Ticker`/`WI_Drawer` (`wi_stuff.c:1503-1536`,
`1772-1793`) just `switch (state)` and delegate. The single-player
`StatCount` phase (`WI_updateStats`, `wi_stuff.c:1330-1434`) is itself a
sub-ladder (`sp_state` 1..10) that ticks the kills/items/secrets
percentages and level-time counters up a few units per tic with a
`sfx_pistol` blip each step and a `sfx_barexp` when each stat caps out, and
sits at `sp_state == 10` waiting for `WI_checkForAccelerate`
(`wi_stuff.c:1470-1498`, fire or use button) to proceed — the same
accelerate check lets a player skip the count-up entirely and jump straight
to the final totals. From there, `WI_initShowNextLoc`
(`wi_stuff.c:752-759`) shows the "entering MAPxx" screen for
`SHOWNEXTLOCDELAY` (4) seconds, and `WI_initNoState`/`WI_updateNoState`
(`wi_stuff.c:730-747`) counts down 10 more tics before calling
`G_WorldDone()` (`wi_stuff.c:743`) — which is what actually schedules the
next level load.

### Finale — `f_finale.c`

`F_StartFinale` (`f_finale.c:96-191`) sets `gamestate = GS_FINALE` and, from
`gamemode`/`gameepisode` (or `gamemap` for `commercial`), selects a
`finaleflat` (tiled background) and `finaletext` (the episode's outro
string from `d_englsh.h`), resetting `finalestage`/`finalecount` to 0.
`finalestage` is the per-episode sub-machine `F_Ticker`/`F_Drawer`
(`f_finale.c:207-249`, `700-736`) switch on:

- **`finalestage == 0`** — text crawl: `F_TextWrite` (`f_finale.c:261-327`)
  tiles `finaleflat` across `screens[0]` then reveals `finaletext` a
  character at a time at `TEXTSPEED` (3 tics/char). `F_Ticker` advances to
  stage 1 once the text has been fully up for `TEXTWAIT` (250) more tics,
  and — because `gamestate` itself isn't changing — manually sets
  `wipegamestate = -1` (`f_finale.c:245`) purely to force `D_Display` to
  run a wipe transition anyway.
- **`finalestage == 1`** — episode-specific payoff: static pics
  (`HELP2`/`VICTORY2`/`ENDPIC`) for episodes 1/2/4, or, for episode 3,
  `F_BunnyScroll` (`f_finale.c:644-694`) — a two-image horizontal scroll
  (`PFUB2`/`PFUB1`) that, once fully scrolled, plays a numbered
  `END0..END6` cartoon-panel sequence with a pistol-shot sound cue per
  panel. Doom II (`commercial`) instead has `F_Ticker` watch for any button
  press after 50 tics and call `F_StartCast()` (`f_finale.c:212-227`,
  `377-389`) — which again forces `wipegamestate = -1`.
- **`finalestage == 2`** — the cast call: `F_CastTicker`
  (`f_finale.c:395-521`) walks a static `castorder[]` table of monster
  types, replaying each one's *actual* `state_t` animation graph (the same
  per-thing state tables `info.c` defines for normal gameplay) via
  `caststate`/`casttics`; `F_CastResponder` (`f_finale.c:502-521`) makes the
  current monster play its death animation on a keypress before the ticker
  advances to the next monster in the list.

## 3. The wipe transition — `f_wipe.c`

**Trigger.** `D_Display` compares `gamestate != wipegamestate`
(`d_main.c:223`) — true automatically on any real state change
(`GS_LEVEL`→`GS_INTERMISSION`, etc.), and also forced on demand by setting
`wipegamestate = -1` (an otherwise-impossible enum value) when code wants a
wipe *without* a `gamestate` change: `G_DoLoadLevel` does this for ordinary
level-to-level loads that stay in `GS_LEVEL` (`g_game.c:472-473`), and the
finale forces it at each internal stage change (`f_finale.c:245`, `379`)
since `GS_FINALE` doesn't change there either.

**Snapshot bracketing.** `wipe_StartScreen` (`f_wipe.c:237-246`) is called
*before* the new frame is drawn (`d_main.c:226`) and copies the
still-on-screen old frame into `screens[2]` via `I_ReadScreen`. The rest of
`D_Display` then draws the new frame into `screens[0]` exactly as normal
(steps 3-10 above). `wipe_EndScreen` (`f_wipe.c:249-259`) then snapshots
that freshly-composited new frame into `screens[3]`, and immediately
`V_DrawBlock`s the *old* frame back over `screens[0]` — so nothing jumps
ahead visually before the melt animation starts.

**The melt loop.** `wipe_ScreenWipe` (`f_wipe.c:262-302`) is called once
per elapsed real tic from a `do`/`while` loop inside `D_Display`
(`d_main.c:331-344`) — which also redraws `M_Drawer()` and calls
`I_FinishUpdate()` on every iteration, so a menu stays visible and animated
throughout the transition. `wipe_ScreenWipe` dispatches through a small
function table (`f_wipe.c:271-275`) keyed by a `wipeno` — two effects are
registered, `wipe_ColorXForm` (per-byte fade toward the target palette
index, 8-bit-only gradient) and the one actually used everywhere,
`wipe_Melt` (`f_wipe.h:30-39`), id's screen melt.

**`wipe_doMelt` algorithm** (`f_wipe.c:172-224`, init at `140-169`):

1. `wipe_initMelt` first runs `wipe_shittyColMajorXform` (its own name for
   itself, `f_wipe.c:50-70`) on both the start and end snapshots — a
   transpose into column-major order, done, per its comment, "to have
   stuff in column-major format" for faster sequential access per column.
2. It seeds one start-delay `y[i]` per (2-pixel-wide, since it's
   transposed to `short`s) column: the first column gets
   `-(M_Random()%16)`, and each subsequent column's delay is the previous
   one's ± {-1, 0, 1} (clamped to never exceed 0) — so neighboring columns
   start within one tic of each other, producing a loosely diagonal
   cascade rather than either a flat drop or fully independent columns.
3. Each tic, `wipe_doMelt` walks every column: while its `y[i]` is still
   negative it just increments toward zero (not yet moving); once it's
   ≥ 0 and below screen height, the column scrolls the *new* frame down
   into view — starting at 1px/tic and accelerating up to 8px/tic — while
   simultaneously backfilling the space revealed above it with the *old*
   frame's own pixels, so each column looks like a torn strip of the old
   screen drooping down to reveal the new one underneath. It reports
   `done` once every column has scrolled its full height.

Only after `wipe_doMelt` reports done does `D_Display`'s wipe loop exit and
resume normal `I_FinishUpdate()`-only frames.
