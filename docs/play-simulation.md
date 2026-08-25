# Play Simulation — the `p_*` engine room

This is a tour of `linuxdoom-1.10`'s **play simulation**: the code that
actually *is* the game world — monsters, missiles, doors, moving floors,
collision, damage. In the [module-prefix table](../CODEBASE.md#how-the-engine-is-organized)
this is the `p_` prefix. Every claim below is grounded in the source with
`file:line` citations; where a mechanism sounds like generic "DOOM engine
folklore," the citation is there so you can check it against this exact
1997 release rather than a modern source port.

This document assumes you've read (or will read) the companion doc on the
top-level game loop and `gamestate_t`/`gameaction_t` state machine
([game-loop-and-state-machine.md](game-loop-and-state-machine.md)). That
doc covers *which screen is showing* (level / intermission / finale / demo).
This doc covers what happens once that machine has decided "we are playing
a level" and calls [`P_Ticker`](../linuxdoom-1.10/p_tick.c#L130) once per
35 Hz game tic — [`g_game.c:729-730`](../linuxdoom-1.10/g_game.c#L729)
shows the handoff directly:

```c
switch (gamestate)
{
  case GS_LEVEL:
    P_Ticker ();
    ST_Ticker ();
    ...
```

There are **two unrelated things in this codebase both called "state
machines"** — the top-level `gamestate_t` and the per-actor `state_t` FSM
described in section 2 below. They share no code and solve different
problems; conflating them is the easiest way to misread this engine.

## 1. The thinker list: one linked list to update everything

DOOM's answer to "how do I update a level full of heterogeneous, mutable
objects in C, with no virtual functions?" is a single intrusive doubly
linked list of `thinker_t`, walked once per tic. Every mobj (monster,
missile, pickup, player body), every moving door, platform, crusher,
flickering light — anything that needs per-tic behavior — is a thinker.

### The struct

[`d_think.h:41-70`](../linuxdoom-1.10/d_think.h#L41):

```c
typedef  void (*actionf_v)();
typedef  void (*actionf_p1)( void* );
typedef  void (*actionf_p2)( void*, void* );

typedef union
{
  actionf_p1	acp1;
  actionf_v	acv;
  actionf_p2	acp2;
} actionf_t;

typedef actionf_t  think_t;

// Doubly linked list of actors.
typedef struct thinker_s
{
    struct thinker_s*	prev;
    struct thinker_s*	next;
    think_t		function;
} thinker_t;
```

`function` is a raw function-pointer union — there's no vtable, no type
tag. The polymorphism trick is entirely structural: **every** dynamic
level-object struct puts a `thinker_t` as its literal first member, so a
`thinker_t*` can be reinterpret-cast back to the concrete type once you
know (by convention, by comparing `function.acp1` against a known
routine) what it actually is. Confirmed embeddings across the codebase:

| Struct | First member | File |
|---|---|---|
| `mobj_t` (monsters, missiles, players, pickups) | `thinker_t thinker;` | [p_mobj.h:210](../linuxdoom-1.10/p_mobj.h#L210) |
| `vldoor_t` (doors) | `thinker_t thinker;` | [p_spec.h:345](../linuxdoom-1.10/p_spec.h#L345) |
| `plat_t` (lifts/platforms) | `thinker_t thinker;` | [p_spec.h:287](../linuxdoom-1.10/p_spec.h#L287) |
| `ceiling_t` (crushers/ceilings) | `thinker_t thinker;` | [p_spec.h:495](../linuxdoom-1.10/p_spec.h#L495) |
| `floormove_t`, `lightflash_t`, `strobe_t`, `glow_t`, `fireflicker_t`, `slidedoor_t` | `thinker_t thinker;` | [p_spec.h](../linuxdoom-1.10/p_spec.h) |
| `degenmobj_t` (a sector's silent sound-origin point) | `thinker_t thinker;` (unused) | [r_defs.h:90](../linuxdoom-1.10/r_defs.h#L90) |

### The list itself

One sentinel node, `thinkercap`, is both head and tail of a circular list
([p_tick.c:47](../linuxdoom-1.10/p_tick.c#L47)):

```c
thinker_t	thinkercap;

void P_InitThinkers (void)
{
    thinkercap.prev = thinkercap.next  = &thinkercap;
}

void P_AddThinker (thinker_t* thinker)
{
    thinkercap.prev->next = thinker;
    thinker->next = &thinkercap;
    thinker->prev = thinkercap.prev;
    thinkercap.prev = thinker;
}
```
([p_tick.c:53-71](../linuxdoom-1.10/p_tick.c#L53)) — new thinkers are
always appended at the tail, right before the sentinel.

Deletion is lazy and worth understanding precisely, because it's what
makes it safe for a thinker to remove *itself* (or another thinker) mid-walk:

```c
void P_RemoveThinker (thinker_t* thinker)
{
  // FIXME: NOP.
  thinker->function.acv = (actionf_v)(-1);
}
```
([p_tick.c:80-84](../linuxdoom-1.10/p_tick.c#L80)) — id's own `FIXME`
comment flags this as a hack, but it's a deliberate one: rather than
unlinking immediately (which would corrupt an in-progress traversal),
`P_RemoveThinker` just stamps the function pointer with a `-1` sentinel.
The *actual* unlink-and-free happens the next time the list is walked:

```c
void P_RunThinkers (void)
{
    thinker_t*	currentthinker;
    currentthinker = thinkercap.next;
    while (currentthinker != &thinkercap)
    {
	if ( currentthinker->function.acv == (actionf_v)(-1) )
	{
	    // time to remove it
	    currentthinker->next->prev = currentthinker->prev;
	    currentthinker->prev->next = currentthinker->next;
	    Z_Free (currentthinker);
	}
	else
	{
	    if (currentthinker->function.acp1)
		currentthinker->function.acp1 (currentthinker);
	}
	currentthinker = currentthinker->next;
    }
}
```
([p_tick.c:101-122](../linuxdoom-1.10/p_tick.c#L101)) — this is the
*entire* "entity update system." One loop, one indirect call per live
thinker, no type dispatch beyond "does this function pointer look like a
tombstone." A thinker whose `function.acp1` is `NULL` (some specials, see
[p_saveg.c:370](../linuxdoom-1.10/p_saveg.c#L370)) is simply skipped —
it still occupies a list slot (used by `activeceilings[]`/stasis, see
§4) but does nothing on its own each tic.

### `P_Ticker`'s per-tic ordering

```c
void P_Ticker (void)
{
    ...
    for (i=0 ; i<MAXPLAYERS ; i++)
	if (playeringame[i])
	    P_PlayerThink (&players[i]);

    P_RunThinkers ();
    P_UpdateSpecials ();
    P_RespawnSpecials ();

    leveltime++;
}
```
([p_tick.c:130-158](../linuxdoom-1.10/p_tick.c#L130)) fixes the order for
every tic of every level:

1. **Players first**, via `P_PlayerThink` (`p_user.c`) — reads that
   player's `ticcmd_t`, moves them, and (relevantly here) calls
   `P_PlayerInSpecialSector` if they're standing in a damage/secret sector
   ([p_user.c:274-275](../linuxdoom-1.10/p_user.c#L274)).
2. **Every other thinker**, in list order (`P_RunThinkers`) — this is
   where every monster, missile, door, and platform gets its per-tic
   update, all through the same one function-pointer call.
3. **Global specials housekeeping** (`P_UpdateSpecials`) — animated flats
   and textures, scrolling line specials, and switch-button timers
   (see §6).
4. **Deathmatch item respawn queue** (`P_RespawnSpecials`).

Note that players are *also* mobjs with a `thinker_t` and sit in the
thinker list too (their `mobj_t.thinker.function.acp1` is
`P_MobjThinker`, same as a monster) — but their *player-specific* input
handling runs once up front, before the generic thinker pass, not through
the thinker mechanism.

## 2. Two state machines — do not confuse them

The top-level game has `gamestate_t` (`GS_LEVEL`/`GS_INTERMISSION`/
`GS_FINALE`/`GS_DEMOSCREEN`, [doomdef.h:127-133](../linuxdoom-1.10/doomdef.h#L127))
and `gameaction_t` (`ga_loadlevel`/`ga_newgame`/`ga_completed`/…,
[d_event.h:53-65](../linuxdoom-1.10/d_event.h#L53)), both driven by
`G_Ticker` in `g_game.c` — that's the subject of
[game-loop-and-state-machine.md](game-loop-and-state-machine.md).

**This is not that.** Every individual `mobj_t` (and, less obviously,
every player's weapon sprite via `p_pspr.c`) is driven by an entirely
separate finite-state machine defined in [info.h](../linuxdoom-1.10/info.h)
and [info.c](../linuxdoom-1.10/info.c): a giant, hand/tool-generated table
of `state_t` records — "generated by multigen utility," per the file
header comment at [info.c:19](../linuxdoom-1.10/info.c#L19). There is no
code-level relationship between the two; the only connection is that
`P_Ticker` (which advances every mobj's `state_t`) only runs at all while
`gamestate == GS_LEVEL`.

### The `state_t` table

[`info.h:1147-1156`](../linuxdoom-1.10/info.h#L1147):

```c
typedef struct
{
  spritenum_t	sprite;
  long		frame;
  long		tics;
  actionf_t	action;
  statenum_t	nextstate;
  long		misc1, misc2;
} state_t;

extern state_t	states[NUMSTATES];
```

Every row is: which sprite/frame to draw, how many tics to stay in this
state, an optional action-function pointer to call, and the `statenum_t`
to transition to next. `NUMSTATES` runs into the hundreds (`S_NULL`
through things like `S_BRAINSTEM`) — see the full enum starting at
[info.h:174](../linuxdoom-1.10/info.h#L174).

Each `mobjtype_t` (monster/item/decoration type) has a `mobjinfo_t`
record ([info.h:1305-1331](../linuxdoom-1.10/info.h#L1305)) whose fields
are almost entirely *entry points into that shared `states[]` table* —
`spawnstate`, `seestate`, `painstate`, `meleestate`, `missilestate`,
`deathstate`, `xdeathstate`, `raisestate`. A concrete example, the
imp/trooper (`MT_TROOP`), from [info.c:1394-1417](../linuxdoom-1.10/info.c#L1394):

```c
{		// MT_TROOP
    3001,		// doomednum
    S_TROO_STND,	// spawnstate
    60,			// spawnhealth
    S_TROO_RUN1,	// seestate
    sfx_bgsit1,		// seesound
    8,			// reactiontime
    0,			// attacksound
    S_TROO_PAIN,	// painstate
    200,		// painchance
    sfx_popain,		// painsound
    S_TROO_ATK1,	// meleestate
    S_TROO_ATK1,	// missilestate
    S_TROO_DIE1,	// deathstate
    S_TROO_XDIE1,	// xdeathstate
    sfx_bgdth1,		// deathsound
    8,			// speed
    20*FRACUNIT,	// radius
    56*FRACUNIT,	// height
    100,		// mass
    0,			// damage
    sfx_bgact,		// activesound
    MF_SOLID|MF_SHOOTABLE|MF_COUNTKILL,	// flags
    S_TROO_RAISE1	// raisestate
```

...and the actual state rows those entry points chain through
([info.c:578-610](../linuxdoom-1.10/info.c#L578)), abbreviated:

```c
{SPR_TROO,0,10,{A_Look},   S_TROO_STND2,0,0},  // S_TROO_STND
{SPR_TROO,1,10,{A_Look},   S_TROO_STND, 0,0},  // S_TROO_STND2
{SPR_TROO,0, 3,{A_Chase},  S_TROO_RUN2, 0,0},  // S_TROO_RUN1
...(8 running frames cycling through A_Chase)...
{SPR_TROO,4, 8,{A_FaceTarget},S_TROO_ATK2,0,0},// S_TROO_ATK1
{SPR_TROO,5, 8,{A_FaceTarget},S_TROO_ATK3,0,0},// S_TROO_ATK2
{SPR_TROO,6, 6,{A_TroopAttack},S_TROO_RUN1,0,0},// S_TROO_ATK3
{SPR_TROO,7, 2,{NULL},     S_TROO_PAIN2,0,0},  // S_TROO_PAIN
{SPR_TROO,7, 2,{A_Pain},   S_TROO_RUN1, 0,0},  // S_TROO_PAIN2
{SPR_TROO,8, 8,{NULL},     S_TROO_DIE2, 0,0},  // S_TROO_DIE1
{SPR_TROO,9, 8,{A_Scream}, S_TROO_DIE3, 0,0},  // S_TROO_DIE2
...
{SPR_TROO,12,-1,{NULL},    S_NULL,      0,0},  // S_TROO_DIE5 (tics=-1: stays forever)
```

`tics == -1` means "never advance on its own" — that's how a corpse frame
persists indefinitely (subject to the nightmare-respawn check in
`P_MobjThinker`, below).

### `P_SetMobjState` — the FSM driver

[`p_mobj.c:53-84`](../linuxdoom-1.10/p_mobj.c#L53):

```c
boolean
P_SetMobjState (mobj_t* mobj, statenum_t state)
{
    state_t*	st;
    do
    {
	if (state == S_NULL)
	{
	    mobj->state = (state_t *) S_NULL;
	    P_RemoveMobj (mobj);
	    return false;
	}
	st = &states[state];
	mobj->state = st;
	mobj->tics = st->tics;
	mobj->sprite = st->sprite;
	mobj->frame = st->frame;

	// Modified handling.
	// Call action functions when the state is set
	if (st->action.acp1)
	    st->action.acp1(mobj);

	state = st->nextstate;
    } while (!mobj->tics);
    return true;
}
```

Two details matter and are easy to get wrong from memory alone:

- The action function fires **the instant the state is *entered***, not
  when its tic timer expires — the comment at line 75-76 flags this as
  "modified handling," i.e. a deliberate id design choice, not an
  accident.
- The `do { … } while (!mobj->tics)` loop means a chain of `tics == 0`
  states is walked *entirely within one call*, synchronously, calling
  every action function along the way, until it reaches a state with a
  nonzero (or `-1`) tic count. `S_NULL` mid-chain deletes the mobj outright
  via `P_RemoveMobj`.

Per-tic advancement happens in `P_MobjThinker`
([p_mobj.c:415-473](../linuxdoom-1.10/p_mobj.c#L415)): after running
`P_XYMovement`/`P_ZMovement` for physics, it decrements `mobj->tics` and,
on hitting zero, calls `P_SetMobjState(mobj, mobj->state->nextstate)`
([p_mobj.c:441-448](../linuxdoom-1.10/p_mobj.c#L441)). If `tics == -1`
(a "resting" state like a corpse) it instead checks nightmare-respawn
eligibility (`MF_COUNTKILL`, `respawnmonsters`, a 12-second minimum, a
`P_Random()` roll) and may call `P_NightmareRespawn`
([p_mobj.c:450-471](../linuxdoom-1.10/p_mobj.c#L450)).

`P_SpawnMobj` ([p_mobj.c:479-534](../linuxdoom-1.10/p_mobj.c#L479))
deliberately does *not* go through `P_SetMobjState` for the initial
`spawnstate` — the comment explains why: "action routines can not be
called yet" (line 507-508), because at spawn time fields like `target`
aren't set up yet. It fills in `state`/`tics`/`sprite`/`frame` by hand,
links the mobj into the world via `P_SetThingPosition` (§3), and only
*then* sets `thinker.function.acp1 = P_MobjThinker` and calls
`P_AddThinker` — so a freshly spawned mobj joins the same list every door
and platform lives in.

## 3. AI lives inside the state machine — `p_enemy.c`

There is no separate "AI scheduler" or per-monster update loop distinct
from the mechanism in §2. A monster "thinks" only in the sense that some
of its `state_t` rows have a non-null `action` pointer, and
`P_SetMobjState`/`P_MobjThinker` call it as a side effect of walking the
FSM. AI cadence is therefore whatever the state's `tics` field says (the
trooper's run states each last 3 tics, so `A_Chase` reconsiders roughly
12x/second while walking).

- **`A_Look`** ([p_enemy.c:604-664](../linuxdoom-1.10/p_enemy.c#L604))
  runs from an idle `standstate`. It first checks
  `actor->subsector->sector->soundtarget` (a sector-wide "something loud
  happened here" pointer set by `P_NoiseAlert`) before falling back to
  `P_LookForPlayers`. On success it plays a see-sound and calls
  `P_SetMobjState (actor, actor->info->seestate)` — jumping the FSM
  straight into the run/chase states.
- **`A_Chase`** ([p_enemy.c:672-776](../linuxdoom-1.10/p_enemy.c#L672))
  is the per-tic "brain" while running: turns toward `movedir`, drops a
  stale target, and then — in order — checks melee range
  (`P_CheckMeleeRange`, [p_enemy.c:174](../linuxdoom-1.10/p_enemy.c#L174)),
  checks missile range (`P_CheckMissileRange`,
  [p_enemy.c:197](../linuxdoom-1.10/p_enemy.c#L197)), and if neither
  applies, walks (`P_Move`, [p_enemy.c:272](../linuxdoom-1.10/p_enemy.c#L272))
  or picks a new heading (`P_NewChaseDir`,
  [p_enemy.c:363](../linuxdoom-1.10/p_enemy.c#L363)). Melee/missile
  decisions are made by calling `P_SetMobjState` to jump into
  `meleestate`/`missilestate` — again, the "decision" *is* a state
  transition, not a separate branch of logic that later happens to
  animate.
- **`A_FaceTarget`** ([p_enemy.c:782-796](../linuxdoom-1.10/p_enemy.c#L782))
  is a one-liner used as the action on attack-windup states (`S_TROO_ATK1`,
  `S_TROO_ATK2` above): turn to face `actor->target`, with a random fuzz
  added if the target is invisible (`MF_SHADOW`).
- **`A_Pain`** ([p_enemy.c:1577-1581](../linuxdoom-1.10/p_enemy.c#L1577))
  is almost embarrassingly small — it just plays `info->painsound`. All
  the actual "got hurt" logic (deciding *whether* to flinch, via
  `painchance`, and driving the FSM into `painstate` to begin with)
  already happened in `P_DamageMobj` (§5) *before* `P_SetMobjState` ever
  reached this action. `A_Pain` only fires because it's attached to
  `S_TROO_PAIN2`, the second frame of the pain animation.

One more thing worth seeing because it shows the thinker list being
walked *from inside* an action function, not just from `P_RunThinkers`:
`A_KeenDie` ([p_enemy.c:566-593](../linuxdoom-1.10/p_enemy.c#L566)) scans
`thinkercap` by hand, filtering for other thinkers whose
`function.acp1 == P_MobjThinker` and matching `type`, to check whether
every Commander Keen on the map is dead before opening a linedef-666
door. The thinker list isn't a hidden implementation detail — game code
reaches into it directly when it needs to.

Also note `P_Move` calling into `P_UseSpecialLine`
([p_enemy.c:321](../linuxdoom-1.10/p_enemy.c#L321)) when a monster's path
is blocked by a usable door line — monsters, not just players, can open
some doors, via the exact same trigger path described in §6.

## 4. Movement & collision — the blockmap and `P_TryMove`

### The blockmap: a uniform grid for broad-phase queries

A DOOM map can have thousands of linedefs; testing a moving thing against
all of them every tic doesn't scale. The **blockmap** is a precomputed
uniform grid over the map, used to cheaply enumerate "which lines/things
are near this point" — DOOM's broad phase.

Cell size is fixed at 128 map units
([p_local.h:38-42](../linuxdoom-1.10/p_local.h#L38)):

```c
#define MAPBLOCKUNITS	128
#define MAPBLOCKSIZE	(MAPBLOCKUNITS*FRACUNIT)
#define MAPBLOCKSHIFT	(FRACBITS+7)
```

On-disk format is a `ML_BLOCKMAP` WAD lump: a 4-`short` header
(origin x, origin y, grid width, grid height) followed by
`width*height` offsets, each pointing into a shared pool of per-cell line
index lists, each list terminated by `-1`. `P_LoadBlockMap`
([p_setup.c:469-490](../linuxdoom-1.10/p_setup.c#L469)) does almost no
transformation beyond endian-swapping and slicing off that header:

```c
void P_LoadBlockMap (int lump)
{
    blockmaplump = W_CacheLumpNum (lump,PU_LEVEL);
    blockmap = blockmaplump+4;
    ...
    bmaporgx = blockmaplump[0]<<FRACBITS;
    bmaporgy = blockmaplump[1]<<FRACBITS;
    bmapwidth = blockmaplump[2];
    bmapheight = blockmaplump[3];

    // clear out mobj chains
    count = sizeof(*blocklinks)* bmapwidth*bmapheight;
    blocklinks = Z_Malloc (count,PU_LEVEL, 0);
    memset (blocklinks, 0, count);
}
```

`blocklinks` is a second, separate grid — allocated fresh every level
load, one `mobj_t*` per cell — used to chain *things* (not lines) through
each mobj's own `bnext`/`bprev` pointers
([p_mobj.h:228-229](../linuxdoom-1.10/p_mobj.h#L228)). Lines are static
per level (baked into the WAD lump); things move every tic, so their
grid membership is maintained live by `P_SetThingPosition` /
`P_UnsetThingPosition` ([p_maputl.c:347-450](../linuxdoom-1.10/p_maputl.c#L347)),
which unlink/relink a mobj's blockmap cell chain *and* its
`sector->thinglist` chain (a completely separate, per-sector linked list
used for sector-scoped queries like crushing or splash damage) every time
its `x`/`y` changes.

Iterating one cell is `P_BlockLinesIterator`
([p_maputl.c:471-506](../linuxdoom-1.10/p_maputl.c#L471)) /
`P_BlockThingsIterator` ([p_maputl.c:512-536](../linuxdoom-1.10/p_maputl.c#L512)):

```c
boolean
P_BlockLinesIterator (int x, int y, boolean(*func)(line_t*) )
{
    ...
    offset = y*bmapwidth+x;
    offset = *(blockmap+offset);
    for ( list = blockmaplump+offset ; *list != -1 ; list++)
    {
	ld = &lines[*list];
	if (ld->validcount == validcount)
	    continue; 	// line has already been checked
	ld->validcount = validcount;
	if ( !func(ld) )
	    return false;
    }
    return true;
}
```

The `validcount` field on `line_t` ([r_defs.h:211](../linuxdoom-1.10/r_defs.h#L211))
is a cheap per-query dedup: since a long diagonal line can appear in
several cells' lists, callers bump a global `validcount` counter once
before a multi-cell scan so each line is only tested once.

### `P_CheckPosition` / `P_TryMove` — check, then commit

`P_CheckPosition` ([p_map.c:374-442](../linuxdoom-1.10/p_map.c#L374)) is
the read-only query: given a thing and a candidate `(x, y)`, build a
bounding box (`tmbbox`), sweep the surrounding blockmap cells (expanded
by `MAXRADIUS` for things, since a thing's blockmap cell is keyed by its
*origin*, not its full extent — [p_map.c:416-419](../linuxdoom-1.10/p_map.c#L416)),
and run two callbacks:

- `PIT_CheckThing` ([p_map.c:252-343](../linuxdoom-1.10/p_map.c#L252)) —
  skull-slam damage, missile impacts (`P_DamageMobj`), and item pickups
  (`P_TouchSpecialThing`, §5) all happen *here*, as a side effect of
  merely checking whether a position is free.
- `PIT_CheckLine` ([p_map.c:189-247](../linuxdoom-1.10/p_map.c#L189)) —
  rejects the move outright for solid one-sided lines, `ML_BLOCKING`, or
  `ML_BLOCKMONSTERS` (non-players only); otherwise calls
  `P_LineOpening` to compute the open floor/ceiling gap the mover would
  have to fit through, tightening the shared `tmfloorz`/`tmceilingz`/
  `tmdropoffz` accumulators. If the line has a nonzero `special`, it's
  appended to a small `spechit[]` array (max `MAXSPECIALCROSS`=8,
  [p_map.c:67-70](../linuxdoom-1.10/p_map.c#L67)) **without processing
  it yet** — the comment right above that array's declaration is
  explicit: *"keep track of special lines as they are hit, but don't
  process them until the move is proven valid"*
  ([p_map.c:65-66](../linuxdoom-1.10/p_map.c#L65)).

`P_TryMove` ([p_map.c:450-517](../linuxdoom-1.10/p_map.c#L450)) wraps
that: call `P_CheckPosition`, then apply the actual movement gates —
enough headroom (`tmceilingz - tmfloorz >= thing->height`), a step-up
limit of 24 units, and a dropoff guard for non-flying/non-`MF_DROPOFF`
things. Only if every gate passes does it commit:

```c
P_UnsetThingPosition (thing);
oldx = thing->x; oldy = thing->y;
thing->floorz = tmfloorz;
thing->ceilingz = tmceilingz;
thing->x = x; thing->y = y;
P_SetThingPosition (thing);

if (! (thing->flags&(MF_TELEPORT|MF_NOCLIP)) )
{
    while (numspechit--)
    {
	ld = spechit[numspechit];
	side = P_PointOnLineSide (thing->x, thing->y, ld);
	oldside = P_PointOnLineSide (oldx, oldy, ld);
	if (side != oldside)
	    if (ld->special)
		P_CrossSpecialLine (ld-lines, oldside, thing);
    }
}
```
([p_map.c:486-514](../linuxdoom-1.10/p_map.c#L486)) — *now* it re-tests
each candidate special line by comparing which side of it the thing was
on before vs. after, and only fires `P_CrossSpecialLine` (§6) for lines
actually crossed. This "collect candidates during the broad check, filter
and act on them only after the move is accepted" shape is the same
pattern used for missile-vs-sky-hack handling in `P_XYMovement`
([p_mobj.c:173-186](../linuxdoom-1.10/p_mobj.c#L173)) and is the
mechanical reason line triggers can't misfire on a rejected move.

`P_TeleportMove` ([p_map.c:114-177](../linuxdoom-1.10/p_map.c#L114)) is
the teleporter's variant: no step/dropoff gates, but it *stomps* —
`PIT_StompThing` ([p_map.c:81-108](../linuxdoom-1.10/p_map.c#L81)) calls
`P_DamageMobj (thing, tmthing, tmthing, 10000)` on anything in the way
(monsters only stomp on the MAP30 boss level; players stomp anywhere).

## 5. Damage & pickups — `p_inter.c`

**`P_TouchSpecialThing`** ([p_inter.c:339-495+](../linuxdoom-1.10/p_inter.c#L339))
is called from `PIT_CheckThing` whenever a `MF_PICKUP` thing's move
overlaps an `MF_SPECIAL` thing. It dispatches purely on
`special->sprite` (not `mobjtype_t`!) via one large `switch` — armor,
health/soul-sphere, keys/skulls, ammo, weapons — mutating `player_t`
fields directly and setting `player->message` for the HUD, then the
caller (`P_TryMove`/`PIT_CheckThing`) removes the picked-up mobj if the
handler didn't early-return.

**`P_DamageMobj`** ([p_inter.c:775-917](../linuxdoom-1.10/p_inter.c#L775))
is the single funnel for all damage — melee, hitscan, splash, slime
floors, telefrags. Simplified shape:

1. Bail if already dead or not `MF_SHOOTABLE`.
2. Apply knockback thrust away from `inflictor` (skipped for the
   chainsaw, per [p_inter.c:806-810](../linuxdoom-1.10/p_inter.c#L806)).
3. If the target is a player: God-mode/invulnerability short-circuit,
   armor absorption math, `player->health -= damage`.
4. `target->health -= damage;` — if that drops to zero or below, hand off
   to `P_KillMobj` ([p_inter.c:668](../linuxdoom-1.10/p_inter.c#L668))
   and return.
5. Otherwise, roll `P_Random() < target->info->painchance` — if it hits,
   **this is where the pain state transition actually happens**:
   `P_SetMobjState (target, target->info->painstate)`
   ([p_inter.c:894-900](../linuxdoom-1.10/p_inter.c#L894)). `A_Pain`
   (§3) only plays a sound a couple of frames later — the *decision* to
   flinch is physics/damage-system logic, not AI logic.
6. Finally, if the target wasn't already fixated on something else, it
   acquires `source` as its new `target`, resets `threshold`, and — if it
   was still idling in its `spawnstate` — jumps straight to `seestate`
   ([p_inter.c:904-915](../linuxdoom-1.10/p_inter.c#L904)): getting shot
   wakes a sleeping monster up exactly the same way spotting a player
   does in `A_Look`.

This is the clearest place in the codebase to see how "physics" (damage
math, knockback), "AI" (target acquisition), and "animation" (the FSM in
§2) are really three views of the same mechanism: they all converge on
calls to `P_SetMobjState`.

## 6. Level specials: thinkers triggered by linedef interaction

A "special" is either a `sector_t.special` (ambient effect: flickering
light, damage floor, secret counter — no trigger needed, see below) or a
`line_t.special` (needs a player/monster to interact with the line).
Both `sector_t` and `line_t` carry a `void* specialdata`
([r_defs.h:130](../linuxdoom-1.10/r_defs.h#L130),
[r_defs.h:214](../linuxdoom-1.10/r_defs.h#L214)) that, when non-null,
points at the thinker currently animating that sector — every `EV_Do*`
function checks `if (sec->specialdata) continue;` before spawning a new
mover, which is what stops a player from re-triggering a door that's
already mid-motion and spawning a second door thinker on top of it.

### The three trigger paths

All three ultimately `switch (line->special)` and dispatch to an `EV_*`
function that allocates a thinker:

- **Cross** — `P_CrossSpecialLine` ([p_spec.c:492-950](../linuxdoom-1.10/p_spec.c#L492)),
  called from `P_TryMove` (§4) the instant a thing's move is committed
  and found to have crossed a special line. Monsters can only trigger a
  short allow-list (teleporters, raise-door, plat-down-wait-up-stay —
  [p_spec.c:520-535](../linuxdoom-1.10/p_spec.c#L520)); everything else
  requires `thing->player`.
- **Use** — `P_UseSpecialLine` (despite living in `p_switch.c`, not
  `p_spec.c` — [p_switch.c:276-653](../linuxdoom-1.10/p_switch.c#L276)),
  reached via `PTR_UseTraverse` ([p_map.c:1095-1123](../linuxdoom-1.10/p_map.c#L1095))
  from `P_UseLines` ([p_map.c:1130-1148](../linuxdoom-1.10/p_map.c#L1130)),
  which traces a `USERANGE`-long ray from the player along their facing
  angle via `P_PathTraverse`. Back sides of lines are rejected except for
  a couple of special-cased line types
  ([p_switch.c:284-297](../linuxdoom-1.10/p_switch.c#L284)).
- **Shoot** — `P_ShootSpecialLine` ([p_spec.c:959-1000](../linuxdoom-1.10/p_spec.c#L959)),
  called from the hitscan/missile traversal (`PTR_ShootTraverse` in
  `p_map.c`) when an attack impacts a special line — used for
  gun-triggered doors/lifts (e.g. special `46`, "OPEN DOOR IMPACT").

Non-repeatable triggers zero out `line->special` right after dispatch
(e.g. [p_spec.c:545-547](../linuxdoom-1.10/p_spec.c#L545)) so the effect
can't be re-fired.

### Example 1: a door (`vldoor_t` / `T_VerticalDoor`)

[`p_spec.h:343-360`](../linuxdoom-1.10/p_spec.h#L343):

```c
typedef struct
{
    thinker_t	thinker;
    vldoor_e	type;
    sector_t*	sector;
    fixed_t	topheight;
    fixed_t	speed;
    int         direction;      // 1 = up, 0 = waiting at top, -1 = down
    int         topwait;        // tics to wait at the top
    int         topcountdown;
} vldoor_t;
```

`EV_DoDoor` ([p_doors.c:264-347](../linuxdoom-1.10/p_doors.c#L264)) —
reached from the *cross* path for tagged doors — walks every sector
matching the line's tag via `P_FindSectorFromLineTag`, and for each one
not already animating:

```c
door = Z_Malloc (sizeof(*door), PU_LEVSPEC, 0);
P_AddThinker (&door->thinker);
sec->specialdata = door;
door->thinker.function.acp1 = (actionf_p1) T_VerticalDoor;
door->sector = sec;
door->type = type;
door->topwait = VDOORWAIT;
door->speed = VDOORSPEED;
```
([p_doors.c:283-292](../linuxdoom-1.10/p_doors.c#L283)) — the exact same
`Z_Malloc` + `P_AddThinker` + "set `function.acp1`" shape as
`P_SpawnMobj` in §2, just with `PU_LEVSPEC` instead of `PU_LEVEL` as the
zone tag. `EV_VerticalDoor` ([p_doors.c:354-499](../linuxdoom-1.10/p_doors.c#L354))
is the *use* path's equivalent — same thinker shape, plus key-card checks
and (if the door already has an active thinker) toggling its existing
`direction` instead of spawning a second one.

`T_VerticalDoor` itself ([p_doors.c:63-198](../linuxdoom-1.10/p_doors.c#L63))
is a tiny state machine over `door->direction` (waiting / initial-wait /
down / up), each tic calling the shared `T_MovePlane` helper
([p_floor.c:48-49](../linuxdoom-1.10/p_floor.c#L48), also used by floors,
platforms, and ceilings) to slide `sector->ceilingheight` toward
`door->topheight` or back down to the floor, and detecting `pastdest`
(finished) or `crushed` (something's in the way — reverse direction,
except for `close`/`blazeClose` which "DO NOT GO BACK UP"
([p_doors.c:156](../linuxdoom-1.10/p_doors.c#L156))). On completion it
self-terminates exactly the way you'd expect from §1:

```c
door->sector->specialdata = NULL;
P_RemoveThinker (&door->thinker);  // unlink and free
```
([p_doors.c:138-139](../linuxdoom-1.10/p_doors.c#L138)).

Sector specials `10` and `14` spawn a `vldoor_t` directly at level-load
time with no trigger at all — `P_SpawnDoorCloseIn30`
([p_doors.c:505-522](../linuxdoom-1.10/p_doors.c#L505)) and
`P_SpawnDoorRaiseIn5Mins` ([p_doors.c:528-550](../linuxdoom-1.10/p_doors.c#L528))
— proving the door thinker doesn't actually care whether it was born from
a linedef interaction or from `P_SpawnSpecials` at map setup.

### Example 2: a platform (`plat_t` / `T_PlatRaise`)

[`p_spec.h:285-300`](../linuxdoom-1.10/p_spec.h#L285) is structurally
identical in spirit — `thinker_t` first, plus `low`/`high`/`wait`/`count`/
`status`/`type`. `EV_DoPlat` ([p_plats.c:138-254](../linuxdoom-1.10/p_plats.c#L138))
allocates and wires it up exactly like `EV_DoDoor`. The interesting
difference is that plats (and ceilings) *also* register in a small
parallel array, `activeplats[MAXPLATS]`
([p_plats.c:45](../linuxdoom-1.10/p_plats.c#L45)), via
`P_AddActivePlat`/`P_RemoveActivePlat` — purely so that a separate switch
special (`EV_StopPlat`, case `54` in `P_CrossSpecialLine`) or a
`perpetualRaise`-type re-trigger (`P_ActivateInStasis`,
[p_plats.c:157](../linuxdoom-1.10/p_plats.c#L157)) can find and pause/
resume a *specific tagged* platform by setting its `status` to
`in_stasis` without touching the generic thinker list at all. `in_stasis`
is itself just a no-op case in `T_PlatRaise`'s switch
([p_plats.c:128-129](../linuxdoom-1.10/p_plats.c#L128)) — the thinker
keeps running every tic, it just does nothing while paused. The thinker
list has no concept of "pause"; individual special types bolt that on
themselves when they need it.

### Ambient specials need no trigger at all

`P_SpawnSpecials` ([p_spec.c:1239-1362](../linuxdoom-1.10/p_spec.c#L1239)),
called once from `P_SetupLevel` (§7), scans every sector at load time and
spawns a thinker directly for any sector whose `special` matches a known
ambient effect — flickering lights (`P_SpawnLightFlash`), strobes
(`P_SpawnStrobeFlash`), glowing light (`P_SpawnGlowingLight`), fire
flicker (`P_SpawnFireFlicker`, [p_lights.c:68-85](../linuxdoom-1.10/p_lights.c#L68)) —
none of which involve a linedef at all. Per-tic damage floors (nukage,
hellslime, super-hellslime) are handled differently again: not as a
thinker, but as a direct call from `P_PlayerThink` →
`P_PlayerInSpecialSector` ([p_spec.c:1009-1071](../linuxdoom-1.10/p_spec.c#L1009),
called at [p_user.c:274-275](../linuxdoom-1.10/p_user.c#L274)) every tic
the player's `mobj` is resting in such a sector. So "level specials" in
DOOM actually cover three distinct wiring styles: load-time ambient
thinkers, linedef-triggered thinkers, and a per-tic direct check with no
thinker at all — all coexisting in the same subsystem.

## 7. Level loading — `p_setup.c` turns a WAD into a world

`P_SetupLevel` ([p_setup.c:584-693](../linuxdoom-1.10/p_setup.c#L584))
is called once per level (new game, warp, or level transition) and is
explicit that ordering matters — *"most of this ordering is important"*
([p_setup.c:648](../linuxdoom-1.10/p_setup.c#L648)):

```c
P_LoadBlockMap (lumpnum+ML_BLOCKMAP);
P_LoadVertexes (lumpnum+ML_VERTEXES);
P_LoadSectors  (lumpnum+ML_SECTORS);
P_LoadSideDefs (lumpnum+ML_SIDEDEFS);   // needs sectors

P_LoadLineDefs (lumpnum+ML_LINEDEFS);   // needs sidedefs, vertexes
P_LoadSubsectors(lumpnum+ML_SSECTORS);
P_LoadNodes    (lumpnum+ML_NODES);
P_LoadSegs     (lumpnum+ML_SEGS);       // needs linedefs, sidedefs, vertexes

rejectmatrix = W_CacheLumpNum (lumpnum+ML_REJECT,PU_LEVEL);
P_GroupLines ();                        // needs everything above

P_LoadThings   (lumpnum+ML_THINGS);     // spawns mobjs — needs subsectors/sectors
```

Every `P_Load*` function follows the same recipe: figure out the element
count from `W_LumpLength(lump) / sizeof(on_disk_struct)`, `Z_Malloc` a
runtime array tagged `PU_LEVEL` (freed automatically on the next level
load, see [CODEBASE.md](../CODEBASE.md#supporting-systems-worth-knowing)'s
zone-memory note), then convert each on-disk record — the raw WAD layout
from [doomdata.h](../linuxdoom-1.10/doomdata.h) — into its runtime
counterpart from [r_defs.h](../linuxdoom-1.10/r_defs.h), byte-swapping
every `short` via the `SHORT()` macro and widening map units to
16.16 fixed point with `<<FRACBITS`.

The on-disk vs. runtime shapes are worth contrasting directly, since the
runtime struct always carries *more*: resolved pointers instead of
indices, plus bookkeeping fields the file format has no room for.

| Lump | On-disk struct | On-disk fields | Runtime struct | What gets added |
|---|---|---|---|---|
| `ML_VERTEXES` | `mapvertex_t` ([doomdata.h:60-64](../linuxdoom-1.10/doomdata.h#L60)) | `short x, y` | `vertex_t` ([r_defs.h:71-76](../linuxdoom-1.10/r_defs.h#L71)) | widened to `fixed_t` |
| `ML_SECTORS` | `mapsector_t` ([doomdata.h:141-150](../linuxdoom-1.10/doomdata.h#L141)) | heights, flat names, light, special, tag | `sector_t` ([r_defs.h:101-135](../linuxdoom-1.10/r_defs.h#L101)) | `thinglist`, `specialdata`, `soundtarget`, `blockbox`, `soundorg`, `lines[]` |
| `ML_LINEDEFS` | `maplinedef_t` ([doomdata.h:84-93](../linuxdoom-1.10/doomdata.h#L84)) | vertex indices, flags/special/tag, sidedef indices | `line_t` ([r_defs.h:179-215](../linuxdoom-1.10/r_defs.h#L179)) | resolved `v1`/`v2`/`frontsector`/`backsector` pointers, `bbox`, `slopetype`, `specialdata` |
| `ML_SIDEDEFS` | `mapsidedef_t` ([doomdata.h:69-78](../linuxdoom-1.10/doomdata.h#L69)) | offsets, texture *names* | `side_t` ([r_defs.h:144-161](../linuxdoom-1.10/r_defs.h#L144)) | texture names resolved to indices via `R_TextureNumForName`, `sector` pointer |
| `ML_SSECTORS` | `mapsubsector_t` ([doomdata.h:153-158](../linuxdoom-1.10/doomdata.h#L153)) | seg count + first seg index | `subsector_t` ([r_defs.h:227-233](../linuxdoom-1.10/r_defs.h#L227)) | `sector` pointer (filled in later by `P_GroupLines`) |
| `ML_SEGS` | `mapseg_t` ([doomdata.h:163-171](../linuxdoom-1.10/doomdata.h#L163)) | vertex/linedef/side indices, angle, offset | `seg_t` ([r_defs.h:240-258](../linuxdoom-1.10/r_defs.h#L240)) | resolved `v1`/`v2`/`sidedef`/`linedef`/`frontsector`/`backsector` |
| `ML_NODES` | `mapnode_t` ([doomdata.h:180-196](../linuxdoom-1.10/doomdata.h#L180)) | partition line, per-child bbox, child indices | `node_t` ([r_defs.h:265-279](../linuxdoom-1.10/r_defs.h#L265)) | widened to fixed point (children stay indices — `NF_SUBSECTOR` bit marks a leaf) |
| `ML_THINGS` | `mapthing_t` ([doomdata.h:203-210](../linuxdoom-1.10/doomdata.h#L203)) | x, y, angle, type, options | *(no runtime struct — consumed immediately)* | `P_SpawnMapThing` turns each record straight into a live `mobj_t` |
| `ML_BLOCKMAP` | raw `short[]` | header + offsets + line-index lists | `blockmap`/`blockmaplump`/`blocklinks` globals | see §4 |
| `ML_REJECT` | raw `byte[]` (sector×sector visibility bitmap) | — | `rejectmatrix` global | used by `P_CheckSight` (`p_sight.c`) as a cheap "these two sectors can never see each other" early-out before doing real line-of-sight tracing |

A few loading details worth calling out because they explain runtime
behavior elsewhere in this doc:

- `P_LoadLineDefs` ([p_setup.c:357-432](../linuxdoom-1.10/p_setup.c#L357))
  precomputes `dx`/`dy`, a `slopetype_t` (horizontal/vertical/positive/
  negative — used by `P_HitSlideLine` in `p_map.c` for wall-sliding), and
  a `bbox[4]` used by `PIT_CheckLine`'s early-out.
- `P_LoadSegs` ([p_setup.c:159-196](../linuxdoom-1.10/p_setup.c#L159))
  is the one place that resolves a seg's `frontsector`/`backsector` from
  its parent linedef and side — segs are BSP-split pieces of linedefs,
  generated offline by the level editor's node builder, not something
  the engine computes.
- `P_GroupLines` ([p_setup.c:499-577](../linuxdoom-1.10/p_setup.c#L499))
  runs *after* everything else: it assigns each subsector's `sector`
  pointer (from its first seg's sidedef), builds each sector's `lines[]`
  array (used by `P_FindLowestFloorSurrounding` and friends in
  `p_spec.c`'s special-height-finding helpers), and computes each
  sector's blockmap-space `blockbox` — the bounding box, in blockmap
  cells, used to limit how far a `T_MovePlane` height change needs to
  search for things to crush.
- `P_LoadThings` ([p_setup.c:301-350](../linuxdoom-1.10/p_setup.c#L301))
  is where skill-level filtering (`mthing->options` bits `1`/`2`/`4`),
  `-nomonsters`, and shareware/registered monster exclusion all happen,
  before handing off to `P_SpawnMapThing` (`p_mobj.c`) — which is the
  function that finally allocates `mobj_t`s and calls `P_AddThinker`,
  tying level loading back into §1's thinker list.

`P_SetupLevel` finishes by calling `P_InitThinkers()` (resetting
`thinkercap` to an empty circular list — note this happens *before* any
loading, at [p_setup.c:622](../linuxdoom-1.10/p_setup.c#L622), so
`P_LoadThings`/`P_SpawnSpecials` populate a clean list) and
`P_SpawnSpecials()` (§6) after everything else is in place.

## 8. Save games — `p_saveg.c` archives the thinker list

Saving/loading a game is, unsurprisingly given everything above, mostly
"walk `thinkercap` and serialize whatever's there." Two passes handle
different thinker categories:

**`P_ArchiveThinkers`** ([p_saveg.c:232-259](../linuxdoom-1.10/p_saveg.c#L232))
handles mobjs specifically — it walks the list, and for any thinker whose
`function.acp1 == P_MobjThinker`, `memcpy`s the whole `mobj_t` out
verbatim, with one crucial fixup: `mobj->state` is a live pointer into
the in-memory `states[]` array, which won't be valid on reload (or on a
different build), so it's rewritten to a plain integer index
(`mobj->state - states`) before being written out. `P_UnArchiveThinkers`
([p_saveg.c:266-323](../linuxdoom-1.10/p_saveg.c#L266)) reverses this —
and, notably, first **destroys every currently-live thinker**
(`P_RemoveMobj` for mobjs, `Z_Free` for everything else) and calls
`P_InitThinkers()` again before repopulating, so a load doesn't have to
reconcile against whatever was already running.

**`P_ArchiveSpecials`** ([p_saveg.c:355-469](../linuxdoom-1.10/p_saveg.c#L355))
handles every *other* thinker type by brute-force pointer comparison
against each known `T_*` function — `T_MoveCeiling`, `T_VerticalDoor`,
`T_MoveFloor`, `T_PlatRaise`, `T_LightFlash`, `T_StrobeFlash`, `T_Glow` —
tagging each with a small `thinkerclass_t`-style enum
([p_saveg.c:329-340](../linuxdoom-1.10/p_saveg.c#L329)) and `memcpy`ing
the concrete struct (`vldoor_t`, `plat_t`, …). The same "pointer isn't
portable" problem shows up again for `sector_t*` fields — e.g.
`ceiling->sector = (sector_t *)(ceiling->sector - sectors);`
([p_saveg.c:395](../linuxdoom-1.10/p_saveg.c#L395)) turns a pointer into
an index for the same reason `mobj->state` did above. On load
(`P_UnArchiveSpecials`, [p_saveg.c:475-585](../linuxdoom-1.10/p_saveg.c#L475))
each restored thinker is re-linked into both `P_AddThinker` *and*
`sector->specialdata`, and ceilings/plats are additionally re-registered
into `activeceilings[]`/`activeplats[]` — the exact same "second, purely
in-memory bookkeeping list" mentioned in §6's platform example has to be
manually reconstructed on load, because it isn't part of the generic
thinker mechanism and so isn't reconstructed automatically just by
re-adding the thinker.

Everything else map-level-but-not-thinker (sector heights/textures/light,
linedef flags/specials/textures) is archived separately and far more
compactly by `P_ArchiveWorld`/`P_UnArchiveWorld`
([p_saveg.c:114-211](../linuxdoom-1.10/p_saveg.c#L114)) as flat arrays of
`short`s, not through the thinker mechanism at all — a reminder that the
thinker list only covers *active, currently-animating* level state, not
the static level geometry itself.
