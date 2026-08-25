# Resource Loading and Memory: WAD Files + Zone Memory

This is a deep dive into two of DOOM's foundational subsystems and how they
depend on each other:

- **WAD files** ([w_wad.h](../linuxdoom-1.10/w_wad.h) /
  [w_wad.c](../linuxdoom-1.10/w_wad.c)) — the on-disk/in-memory format that
  holds every game asset (maps, textures, sprites, sounds, music) as flat,
  named "lumps", plus the load-time lookup table built from them.
- **Zone memory** ([z_zone.h](../linuxdoom-1.10/z_zone.h) /
  [z_zone.c](../linuxdoom-1.10/z_zone.c)) — DOOM's private heap allocator,
  carved out of a single upfront `malloc`, with a "purge tag" on every block
  that tells the allocator whether it is ever allowed to reclaim that memory
  behind the caller's back.

The two are not really separable in practice: [r_data.c](../linuxdoom-1.10/r_data.c)
shows that the WAD lump cache *is* zone memory — lumps live in the same heap
as everything else, distinguished only by the tag they were allocated with.

## 1. The WAD format: a flat, name-addressed blob store

A WAD ("Where's All the Data") file has exactly two structural pieces: a
12-byte header and a directory of fixed-size entries. Both are defined in
[w_wad.h](../linuxdoom-1.10/w_wad.h):

```c
typedef struct
{
    // Should be "IWAD" or "PWAD".
    char		identification[4];
    int			numlumps;
    int			infotableofs;
} wadinfo_t;                                   // w_wad.h:36-42

typedef struct
{
    int			filepos;
    int			size;
    char		name[8];
} filelump_t;                                  // w_wad.h:45-51
```

`identification` is the magic number, and it is exactly two possible
4-character strings: `"IWAD"` (a complete, standalone game data set — the
commercial/shareware game) or `"PWAD"` ("patch WAD" — a partial, add-on
file meant to be loaded alongside an IWAD). `W_AddFile` checks for exactly
these two strings and calls `I_Error` if neither matches
([w_wad.c](../linuxdoom-1.10/w_wad.c):185-195).

`infotableofs` points to the **directory**: `numlumps` back-to-back
`filelump_t` records, each just a byte offset (`filepos`), a byte count
(`size`), and an 8-character name (`name`, not necessarily
NUL-terminated if it fills all 8 bytes). That's the entire format. There
are no subdirectories, no per-lump type tags, no compression, no
alignment padding — a lump is however many raw bytes `size` says it is,
starting at `filepos`, and the "type" of a lump (is this a flat? a
sprite? raw map geometry? a sound effect?) is inferred entirely from its
name and its position relative to marker lumps like `S_START`/`S_END` or
`F_START`/`F_END` (see §4 below and [r_data.c](../linuxdoom-1.10/r_data.c):585-587,
608-609). The whole design is a single indirection: name → (offset, size)
→ raw bytes, nothing more.

`W_AddFile` reads the header, seeks to `infotableofs`, and reads the whole
directory into a stack buffer via `alloca` ([w_wad.c](../linuxdoom-1.10/w_wad.c):198-201).
Multi-byte header fields are byte-order-corrected with the `LONG()` macro
from `m_swap.h` since WADs are little-endian on disk — this is the
`NORMALUNIX`/Linux port of code originally written for DOS.

There's a second, non-WAD case in the same function: if the filename
doesn't end in `.wad`, the whole file is treated as *one lump*, named
after the file's base name (`ExtractFileBase`,
[w_wad.c](../linuxdoom-1.10/w_wad.c):85-114). This is how single-lump
files like demo `.lmp` recordings get injected into the same lump
namespace as WAD contents.

## 2. In-memory representation and multi-WAD merging

On-disk `filelump_t` entries get copied into an in-memory array of a
different, larger struct, `lumpinfo_t`:

```c
typedef struct
{
    char	name[8];
    int		handle;
    int		position;
    int		size;
} lumpinfo_t;                                  // w_wad.h:56-62
```

The difference from `filelump_t` is the `handle` field: each lump
remembers *which open file descriptor* it came from, because DOOM can be
loading lumps out of several different WAD files simultaneously (see
below).

The global state is exactly three variables
([w_wad.c](../linuxdoom-1.10/w_wad.c):61-64):

```c
lumpinfo_t*  lumpinfo;   // one entry per lump, across ALL loaded files
int          numlumps;   // total lump count
void**       lumpcache;  // parallel array: cached pointer per lump, or NULL
```

### `W_InitMultipleFiles`: the entire mod-loading mechanism

```c
void W_InitMultipleFiles (char** filenames)
{
    int		size;

    numlumps = 0;
    lumpinfo = malloc(1);

    for ( ; *filenames ; filenames++)
	W_AddFile (*filenames);

    if (!numlumps)
	I_Error ("W_InitFiles: no files found");

    size = numlumps * sizeof(*lumpcache);
    lumpcache = malloc (size);
    if (!lumpcache)
	I_Error ("Couldn't allocate lumpcache");
    memset (lumpcache,0, size);
}
```
([w_wad.c](../linuxdoom-1.10/w_wad.c):292-316)

It takes a NUL-terminated list of filenames and calls `W_AddFile` on each,
*in order*. `W_AddFile` never truncates or replaces `lumpinfo` — it always
appends: it computes `startlump = numlumps` for the file it's about to
add, `realloc`s the global `lumpinfo` array to the new total size, and
fills in only the newly-added tail
([w_wad.c](../linuxdoom-1.10/w_wad.c):170,198-222). So after
`W_InitMultipleFiles` returns, `lumpinfo[0 .. numlumps-1]` is the
concatenation of every lump from every file, in load order, with **no
deduplication at load time** — the same name (e.g. `TITLEPIC`, or a
level's `THINGS` lump) can legally appear many times across the array.

Who supplies this file list? [d_main.c](../linuxdoom-1.10/d_main.c)
builds the `wadfiles[]` array by first pushing the identified IWAD
(`doom.wad`, `doom2.wad`, `doomu.wad`, `plutonia.wad`, `tnt.wad`, or the
shareware `doom1.wad`, chosen in `IdentifyVersion`,
[d_main.c](../linuxdoom-1.10/d_main.c):621-707 via `D_AddFile`), then
appending any `-file` command-line arguments
([d_main.c](../linuxdoom-1.10/d_main.c):938-946):

```c
p = M_CheckParm ("-file");
if (p)
{
    modifiedgame = true;            // homebrew levels
    while (++p != myargc && myargv[p][0] != '-')
	D_AddFile (myargv[p]);
}
```

`D_AddFile` just appends to the end of the `wadfiles[]` list
([d_main.c](../linuxdoom-1.10/d_main.c):543-555). So the final call is
`W_InitMultipleFiles(wadfiles)` with the IWAD first and every `-file` PWAD
after it, in command-line order
([d_main.c](../linuxdoom-1.10/d_main.c):1021).

### Lookup: `W_CheckNumForName` scans backwards

```c
int W_CheckNumForName (char* name)
{
    ...
    // scan backwards so patch lump files take precedence
    lump_p = lumpinfo + numlumps;

    while (lump_p-- != lumpinfo)
    {
	if ( *(int *)lump_p->name == v1
	     && *(int *)&lump_p->name[4] == v2)
	{
	    return lump_p - lumpinfo;
	}
    }
    return -1;
}
```
([w_wad.c](../linuxdoom-1.10/w_wad.c):351-390)

(It compares names as two packed 4-byte integers rather than with
`strncmp`, an 8-byte case-insensitive compare done in two `int`
comparisons — cheap on 1993-era CPUs. The name is upper-cased into a
local buffer first via `strupr`, [w_wad.c](../linuxdoom-1.10/w_wad.c):364-370.)

Because the scan starts at `numlumps - 1` and walks *toward* index 0, and
because later-loaded files occupy the higher indices, **the first match
found is always the instance from the most-recently-loaded file that
contains that name.** `W_GetNumForName` is the same lookup with a fatal
`I_Error` if nothing is found ([w_wad.c](../linuxdoom-1.10/w_wad.c):399-409)
— used for lumps the engine considers mandatory (e.g. `TEXTURE1`,
`COLORMAP`).

This backward scan over a flat concatenated array *is* DOOM's entire
mod-loading system. There is no merge logic, no per-lump "override" flag,
no manifest — a PWAD replaces an IWAD lump (or another PWAD's lump)
purely by being loaded later and sharing its 8-character name, so the
backward scan hits the new copy first and the old one becomes permanently
unreachable by name (it's still sitting in `lumpinfo`/uses memory for its
directory entry, but `W_CheckNumForName` will never return its index
again). A PWAD that only contains a single replacement texture or one
level lump silently shadows just that lump; everything else still
resolves to the IWAD's copy. The code comment says it outright: "Lump
names can appear multiple times. The name searcher looks backwards, so a
later file does override all earlier ones."
([w_wad.c](../linuxdoom-1.10/w_wad.c):288-290).

## 3. Lazy loading and the lump cache

Loading every lump from every WAD up front would be both slow and
wasteful — most lumps (most sprite frames, most sounds, most flats) are
never touched in a given level. So `lumpinfo` only records *where* each
lump lives; the actual bytes are pulled off disk on first use and then
memoized:

```c
void* W_CacheLumpNum (int lump, int tag)
{
    byte* ptr;

    if ((unsigned)lump >= numlumps)
	I_Error ("W_CacheLumpNum: %i >= numlumps",lump);

    if (!lumpcache[lump])
    {
	// read the lump in
	ptr = Z_Malloc (W_LumpLength (lump), tag, &lumpcache[lump]);
	W_ReadLump (lump, lumpcache[lump]);
    }
    else
    {
	Z_ChangeTag (lumpcache[lump],tag);
    }

    return lumpcache[lump];
}
```
([w_wad.c](../linuxdoom-1.10/w_wad.c):475-500)

`lumpcache` is a `void*` array with one slot per lump, zero-initialized
by `W_InitMultipleFiles` ([w_wad.c](../linuxdoom-1.10/w_wad.c):309-315).
A `NULL` slot means "never loaded" (or "was loaded, then reclaimed by the
allocator" — see §5); a non-`NULL` slot is a live zone-memory pointer to
the lump's raw bytes. `W_CacheLumpName` is a thin wrapper that resolves a
name to an index first (`W_CacheLumpNum(W_GetNumForName(name), tag)`,
[w_wad.c](../linuxdoom-1.10/w_wad.c):507-513) — this is the entry point
almost everything else in the engine actually calls.

On a cache miss, the lump's exact size (`W_LumpLength`,
[w_wad.c](../linuxdoom-1.10/w_wad.c):416-422, just `lumpinfo[lump].size`)
is handed to `Z_Malloc`, and — notice the third argument — the *address
of the cache slot itself* (`&lumpcache[lump]`) is passed as the zone
allocator's "user" pointer. That is what lets the allocator null out
`lumpcache[lump]` automatically if it ever evicts the block; see §5.
`W_ReadLump` then does the actual `lseek`/`read` off the lump's file
handle into that freshly allocated block
([w_wad.c](../linuxdoom-1.10/w_wad.c):431-467). On a cache *hit*, no I/O
happens at all — the code just calls `Z_ChangeTag` to update the block's
purge tag (e.g. a lump that was cached `PU_CACHE` and is now needed for
something more durable gets re-tagged `PU_STATIC`, or vice versa).

Reloadable lumps (filenames prefixed with `~`, used by the `-wart` debug
warp hack to let a single map WAD be re-read from disk without
restarting) are handled by `W_Reload`, which explicitly `Z_Free`s any
cached lumps in that file's range before re-reading the directory
([w_wad.c](../linuxdoom-1.10/w_wad.c):236-275) — a special case, not the
general path.

## 4. Zone memory: a private heap with tag-based bulk eviction

### Why not just use libc `malloc`/`free`?

The header comment calls out the actual constraint directly: "It is of no
value to free a cachable block, because it will get overwritten
automatically if needed." ([z_zone.c](../linuxdoom-1.10/z_zone.c):39-40).
On a 1993 machine with a few megabytes of RAM (the Linux port's own
default, `mb_used = 6` MB total zone, [i_system.c](../linuxdoom-1.10/i_system.c):51,
handed to `Z_Init` via `I_ZoneBase` which does one `malloc(mb_used*1024*1024)`,
[i_system.c](../linuxdoom-1.10/i_system.c):76-80), DOOM needs two things a
generic allocator of that era doesn't give it cheaply:

1. **Bulk, structural frees.** When a level ends, hundreds of individual
   allocations (thinkers, path-finding scratch data, per-level-only lump
   caches) all need to go away at once. Walking every pointer and calling
   `free()` on each is error-prone and slow; DOOM instead wants to say
   "free everything tagged `PU_LEVEL` or higher" in one pass.
2. **Reclaim-on-demand for things that are cheap to regenerate.** A
   composited wall texture or a cached WAD lump costs only a WAD read or
   a bit of CPU to recreate. Rather than track a working set and evict it
   with custom LRU logic, DOOM just marks such an allocation "purgeable"
   and lets the *allocator itself* steal that memory the next time it's
   needed elsewhere, with the guarantee that whoever asked for that
   memory will simply ask again (cache miss → reload) rather than crash.

A stock `malloc` gives you neither: freeing requires an explicit pointer,
and there is no notion of "you may take this back if you need to."

### Layout: one big arena, one intrusive doubly-linked list

`Z_Init` gets a single flat buffer from `I_ZoneBase` and treats the whole
thing as one `memzone_t` header followed by one giant free block:

```c
void Z_Init (void)
{
    memblock_t*	block;
    int		size;

    mainzone = (memzone_t *)I_ZoneBase (&size);
    mainzone->size = size;

    mainzone->blocklist.next =
	mainzone->blocklist.prev =
	block = (memblock_t *)( (byte *)mainzone + sizeof(memzone_t) );

    mainzone->blocklist.user = (void *)mainzone;
    mainzone->blocklist.tag = PU_STATIC;
    mainzone->rover = block;

    block->prev = block->next = &mainzone->blocklist;
    block->user = NULL;             // NULL indicates a free block.
    block->size = mainzone->size - sizeof(memzone_t);
}
```
([z_zone.c](../linuxdoom-1.10/z_zone.c):93-116)

Every block in the zone — free or allocated — is a `memblock_t`:

```c
typedef struct memblock_s
{
    int			size;   // including the header and possibly tiny fragments
    void**		user;   // NULL if a free block
    int			tag;    // purgelevel
    int			id;     // should be ZONEID
    struct memblock_s*	next;
    struct memblock_s*	prev;
} memblock_t;                                  // z_zone.h:58-66
```

This is a classic **intrusive doubly-linked list carved directly out of
the arena** — there is no separate metadata table; the block header sits
immediately before the payload in the same buffer, and `next`/`prev`
chain through the arena in address order. `mainzone->blocklist` is a
permanent sentinel/dummy node (its `user` is set to the zone itself so it
is never mistaken for free or purgeable) that makes the list circular
with no special-cased head or tail
([z_zone.c](../linuxdoom-1.10/z_zone.c):67-86, comment: "There is never
any space between memblocks, and there will never be two contiguous free
memblocks."). That invariant — no gaps, adjacent free blocks always
coalesced — is what keeps the allocator's bookkeeping O(1) per merge
(see `Z_Free` below) instead of needing a separate free list to search.

`mainzone->rover` caches "the last place we found or made room," so
successive `Z_Malloc` calls don't restart the scan from the beginning of
the arena every time — an amortization trick for what is otherwise a
linear first-fit search.

### Purge tags: the eviction policy encoded as a number

```c
// ZONE MEMORY
// PU - purge tags.
// Tags < 100 are not overwritten until freed.
#define PU_STATIC	1	// static entire execution time
#define PU_SOUND	2	// static while playing
#define PU_MUSIC	3	// static while playing
#define PU_DAVE		4	// anything else Dave wants static
#define PU_LEVEL	50	// static until level exited
#define PU_LEVSPEC	51      // a special thinker in a level
// Tags >= 100 are purgable whenever needed.
#define PU_PURGELEVEL	100
#define PU_CACHE	101
```
([z_zone.h](../linuxdoom-1.10/z_zone.h):34-44)

The comment states the entire policy as one numeric rule: **tag < 100
means the allocator will never take this block back on its own — only an
explicit `Z_Free`/`Z_FreeTags` call releases it. Tag >= 100 means the
allocator is free to silently reclaim the block the moment it needs the
space**, no matter who's still holding the pointer.

What each tag is *for*, in practice:
- `PU_STATIC` — engine-lifetime data (compiled texture tables, sprite
  definitions; see all the `Z_Malloc(..., PU_STATIC, 0)` calls building
  `textures[]`, `texturecolumnlump[]`, etc. in
  [r_data.c](../linuxdoom-1.10/r_data.c):482-488).
- `PU_SOUND`/`PU_MUSIC` — alive only while that sound/track is actually
  playing.
- `PU_LEVEL` — lives exactly as long as the current map. `P_SetupLevel`
  (called every time a new level is entered, including on level-to-level
  transitions) frees the *previous* level's allocations in one pass with
  `Z_FreeTags (PU_LEVEL, PU_PURGELEVEL-1);`
  ([p_setup.c](../linuxdoom-1.10/p_setup.c):618) right before building the
  new level's data. Everything level-scoped goes in under this tag: map
  geometry (`vertexes`, `segs`, `subsectors`, `sectors`, `nodes`, `lines`,
  `sides`, the blockmap, the reject matrix — all `Z_Malloc(..., PU_LEVEL,
  0)` or `W_CacheLumpNum(..., PU_LEVEL)` in
  [p_setup.c](../linuxdoom-1.10/p_setup.c):134-659) and every live map
  object/thinker (`Z_Malloc (sizeof(*mobj), PU_LEVEL, NULL)` in
  [p_mobj.c](../linuxdoom-1.10/p_mobj.c):490, and the analogous
  door/plat/ceiling/light thinkers restored by savegame loading in
  [p_saveg.c](../linuxdoom-1.10/p_saveg.c):299-570). One
  `Z_FreeTags` call releases the entire previous level's world state —
  geometry, thinkers, and any `PU_LEVEL`-cached lumps like the blockmap —
  without the game ever having to walk that data and free it piece by
  piece.
- `PU_LEVSPEC` — level-scoped "special" thinkers (doors, platforms),
  freed by the same bulk sweep as `PU_LEVEL`.
- `PU_PURGELEVEL` — not really used as an allocation tag itself so much
  as the *boundary value*: anything `>= PU_PURGELEVEL` is purgeable.
- `PU_CACHE` — the "purge me first, I'll reload myself" tag: this is what
  cached WAD lumps and derived/composited render resources use (see §5).

Because it's just an integer comparison, `Z_FreeTags(lowtag, hightag)`
implements "bulk free everything in this tag range" as a single linear
walk of the block list, freeing (and, per `Z_Free`, auto-coalescing) any
block whose tag falls in `[lowtag, hightag]`
([z_zone.c](../linuxdoom-1.10/z_zone.c):296-318). This is the mechanism
that makes "throw away the whole level's memory at once" a single
function call instead of a graph walk with matched `free()`s.

### `Z_Malloc`: scan, evict-if-purgeable, split, allocate

```c
void* Z_Malloc (int size, int tag, void* user)
{
    ...
    size = (size + 3) & ~3;          // round up to 4 bytes
    size += sizeof(memblock_t);      // account for header

    base = mainzone->rover;
    if (!base->prev->user)
	base = base->prev;            // absorb a free block sitting behind us

    rover = base;
    start = base->prev;

    do
    {
	if (rover == start)
	    I_Error ("Z_Malloc: failed on allocation of %i bytes", size);

	if (rover->user)
	{
	    if (rover->tag < PU_PURGELEVEL)
	    {
		// can't touch it — skip past
		base = rover = rover->next;
	    }
	    else
	    {
		// purgeable — evict it and reclaim its space
		base = base->prev;
		Z_Free ((byte *)rover+sizeof(memblock_t));
		base = base->next;
		rover = base->next;
	    }
	}
	else
	    rover = rover->next;
    } while (base->user || base->size < size);

    // ... split off a MINFRAGMENT(64)-byte-or-larger leftover as a new
    // free block, otherwise let base absorb the slack ...

    if (user)
    {
	base->user = user;
	*(void **)user = (void *) ((byte *)base + sizeof(memblock_t));
    }
    else
    {
	if (tag >= PU_PURGELEVEL)
	    I_Error ("Z_Malloc: an owner is required for purgable blocks");
	base->user = (void *)2;       // in use, but unowned
    }
    base->tag = tag;
    mainzone->rover = base->next;
    base->id = ZONEID;

    return (void *) ((byte *)base + sizeof(memblock_t));
}
```
([z_zone.c](../linuxdoom-1.10/z_zone.c):183-289, elided the fragment-split
block at 248-265)

This is a **first-fit allocator with automatic, transparent eviction
folded into the search**: walking forward from the rover, any occupied
block that is purgeable (`tag >= PU_PURGELEVEL`) is simply freed in place
the moment the scan walks over it — even if the final allocation doesn't
end up landing exactly there — while any non-purgeable occupied block is
skipped. The loop only terminates once it has accumulated (via
coalescing) a free run at `base` that's big enough for `size`, or it has
wrapped all the way around the circular list without finding one, which
is a hard `I_Error` (there is no growing the arena — the zone is a fixed
size for the process's entire lifetime). This is exactly why `PU_CACHE`
data is safe to blow away without warning: it will only ever be evicted
by a *later allocation* actively needing that space, and the very
existence of that eviction is what "purgeable, reload on demand" means in
practice.

The critical invariant enforced here: **a purgeable block (`tag >=
PU_PURGELEVEL`) must have a real `user` pointer** — `Z_Malloc` refuses
`tag >= PU_PURGELEVEL` with a `NULL` user (z_zone.c:275-276), and
`Z_ChangeTag2` enforces the same thing when retagging
([z_zone.c](../linuxdoom-1.10/z_zone.c):440-441). That's because eviction
has to be able to null out whoever's holding the pointer (see `Z_Free`
below) — a purgeable block with no owner would leave a dangling pointer
somewhere with nobody able to know it went away.

### `Z_Free`: clear the owner, mark free, coalesce both neighbors

```c
void Z_Free (void* ptr)
{
    memblock_t*	block;
    memblock_t*	other;

    block = (memblock_t *) ( (byte *)ptr - sizeof(memblock_t));

    if (block->id != ZONEID)
	I_Error ("Z_Free: freed a pointer without ZONEID");

    if (block->user > (void **)0x100)
    {
	// clear the user's mark
	*block->user = 0;
    }

    block->user = NULL;
    block->tag = 0;
    block->id = 0;

    other = block->prev;
    if (!other->user)
    {
	// merge with previous free block
	...
    }
    other = block->next;
    if (!other->user)
    {
	// merge the next free block onto the end
	...
    }
}
```
([z_zone.c](../linuxdoom-1.10/z_zone.c):122-172)

Two things worth calling out:

- `*block->user = 0` is the payoff of requiring an owner pointer: freeing
  (whether explicit or via eviction inside `Z_Malloc`) reaches back
  through the stored `user` pointer and zeroes out *the caller's own
  pointer variable* — for a WAD lump this is literally `lumpcache[lump]`
  itself, since that's the address `W_CacheLumpNum` passed as `user`
  ([w_wad.c](../linuxdoom-1.10/w_wad.c):490). So the moment the zone
  allocator reclaims a cached lump behind the scenes,
  `lumpcache[lump]` snaps back to `NULL` automatically, and the very
  next `W_CacheLumpNum` call on that lump sees a cache miss and
  transparently reloads it. The `> (void**)0x100` guard exists because
  unowned blocks store the sentinel value `2` in `user`
  ([z_zone.c](../linuxdoom-1.10/z_zone.c):279) rather than a real
  pointer, and small values like that must not be dereferenced.
- Freeing always attempts to merge with both the previous and next
  blocks if they're free (`!other->user`), maintaining the "never two
  adjacent free blocks" invariant in O(1). If the block being absorbed
  was where `mainzone->rover` pointed, `rover` is walked back so it never
  dangles into a block that no longer starts where the rover thinks it
  does.

### Corruption detection: the `ZONEID` magic number

```c
#define ZONEID	0x1d4a11
```
([z_zone.c](../linuxdoom-1.10/z_zone.c):43)

Every live block's `id` field is stamped with this constant at the end of
`Z_Malloc` ([z_zone.c](../linuxdoom-1.10/z_zone.c):286), and cleared to 0
by `Z_Free` ([z_zone.c](../linuxdoom-1.10/z_zone.c):144). Both `Z_Free`
and `Z_ChangeTag2` check it before trusting the block header at all
(z_zone.c:129-130, 437-438) — this catches the classic intrusive-header
corruption bug: if calling code overruns its allocation by even a few
bytes, it stomps into the *next* block's header, and the first sign is
this ID no longer matching `0x1d4a11` on that next block's next
free/retag, turning silent heap corruption into an immediate, localized
`I_Error` instead of a crash arbitrarily far away in unrelated code.

The check is actually done *twice* for `Z_ChangeTag`, because it isn't a
plain function — it's a macro that duplicates the ID check itself before
even calling the real implementation, specifically so the error message
can report the call site:

```c
#define Z_ChangeTag(p,t) \
{ \
      if (( (memblock_t *)( (byte *)(p) - sizeof(memblock_t)))->id!=0x1d4a11) \
	  I_Error("Z_CT at "__FILE__":%i",__LINE__); \
	  Z_ChangeTag2(p,t); \
};
```
([z_zone.h](../linuxdoom-1.10/z_zone.h):72-77)

`__FILE__`/`__LINE__` only expand usefully at the macro's call site, not
inside a normal function body, so this is a preprocessor trick purely to
get a useful "corruption detected at w_wad.c:496"-style error out of what
would otherwise just say "Z_ChangeTag: freed a pointer without ZONEID"
with no indication of which of the engine's many `Z_ChangeTag` call sites
triggered it. (Note the macro's dangling-`if`/no-`else` shape means the
`I_Error(...)` and the `Z_ChangeTag2(...)` statement are actually both
unconditionally reachable as separate statements after the `if` — the
`I_Error` call terminates the process on failure so it doesn't matter in
practice, but it's a latent footgun of the macro as written.)

### Heap validation: `Z_CheckHeap`

```c
void Z_CheckHeap (void)
{
    memblock_t*	block;

    for (block = mainzone->blocklist.next ; ; block = block->next)
    {
	if (block->next == &mainzone->blocklist)
	    break;

	if ( (byte *)block + block->size != (byte *)block->next)
	    I_Error ("Z_CheckHeap: block size does not touch the next block\n");

	if ( block->next->prev != block)
	    I_Error ("Z_CheckHeap: next block doesn't have proper back link\n");

	if (!block->user && !block->next->user)
	    I_Error ("Z_CheckHeap: two consecutive free blocks\n");
    }
}
```
([z_zone.c](../linuxdoom-1.10/z_zone.c):399-420)

This walks the whole list checking the three structural invariants the
allocator depends on everywhere else: blocks are contiguous with no
gaps, the back-links agree with the forward-links, and no two adjacent
blocks are both free (which would mean a missed coalesce and wasted,
fragmentable space). `Z_DumpHeap`/`Z_FileDumpHeap` are the same walk but
printing every block's address/size/user/tag instead of asserting
(z_zone.c:326-392) — diagnostic tooling, not used in the hot path.

## 5. How the two systems interlock

The clearest statement of the relationship is architectural: **the WAD
lump cache is not a separate cache with its own eviction policy bolted on
top of the OS or libc heap — it is a set of ordinary zone-memory
allocations that happen to be tagged in a way that lets the zone
allocator evict them whenever it wants.** `W_CacheLumpNum` doesn't
implement any caching logic of its own beyond "is `lumpcache[lump]` still
non-NULL"; all the actual memory-pressure handling is `Z_Malloc`'s job,
triggered incidentally the next time *anything* in the engine allocates
enough purgeable-tagged memory to need the space.

Concretely, from [r_data.c](../linuxdoom-1.10/r_data.c) (grepping the
file for `Z_Malloc`/`PU_` shows the pattern directly, rather than any
single "cache" abstraction):

- **Raw WAD patches used as texture ingredients are cached `PU_CACHE`.**
  In `R_GenerateComposite`, each source patch lump is fetched with
  `realpatch = W_CacheLumpNum (patch->patch, PU_CACHE);`
  ([r_data.c](../linuxdoom-1.10/r_data.c):258) — same call in
  `R_GenerateLookup` (`r_data.c`:330) and in `R_GetColumn`'s
  single-patch fast path (`r_data.c`:395). These are throwaway inputs:
  once the composite texture has been drawn from them, there's no reason
  to keep the *source* patch pinned in memory, so it's tagged as
  freely reclaimable from the moment it's loaded.
- **The composited texture itself starts `PU_STATIC` while being built,
  then is explicitly demoted to `PU_CACHE` once finished:**
  ```c
  block = Z_Malloc (texturecompositesize[texnum], PU_STATIC,
		    &texturecomposite[texnum]);
  ...
  // Now that the texture has been built in column cache,
  //  it is purgable from zone memory.
  Z_ChangeTag (block, PU_CACHE);
  ```
  ([r_data.c](../linuxdoom-1.10/r_data.c):244-246, 288). The `PU_STATIC`
  tag during construction matters: `R_GenerateComposite` is still writing
  into `block` (via `R_DrawColumnInCache`) at that point, and if it were
  tagged purgeable from the start, a *nested* `Z_Malloc` call triggered
  by, say, `W_CacheLumpNum` loading one of the source patches on a cache
  miss could legally steal `block`'s memory mid-construction. Building
  as `PU_STATIC` and only relabeling `PU_CACHE` once the data is complete
  and safe to lose is a deliberate ordering, not an accident.
- **Sprite/flat precaching in `R_PrecacheLevel` also uses `PU_CACHE`
  throughout** — `W_CacheLumpNum(lump, PU_CACHE)` for flats
  ([r_data.c](../linuxdoom-1.10/r_data.c):779), textures' source patches
  ([r_data.c](../linuxdoom-1.10/r_data.c):814), and sprite frames
  ([r_data.c](../linuxdoom-1.10/r_data.c):841). The comment/purpose of
  this function is to warm the cache for a level's actually-visible
  graphics up front so the first frame doesn't stall on disk reads one
  lump at a time — but everything it warms is still purgeable, so under
  memory pressure later in that same level, any of it can still be
  evicted and silently reloaded on next access.
- **By contrast, the tables *describing* textures — the `texture_t`
  structs, the per-texture column/offset/width-mask/height arrays, the
  `PNAMES`-derived patch lookup table — are allocated `PU_STATIC`** in
  `R_InitTextures` ([r_data.c](../linuxdoom-1.10/r_data.c):482-488,
  525-527, 548-549, 570) and never purged. These are small, one-time,
  engine-lifetime metadata; only the (potentially large, per-texture,
  regenerable) *pixel data* is treated as cache.
- The `PNAMES`/`TEXTURE1`/`TEXTURE2` lumps themselves are cached
  `PU_STATIC` while `R_InitTextures` parses them
  ([r_data.c](../linuxdoom-1.10/r_data.c):448, 463, 470) and then
  explicitly `Z_Free`'d once no longer needed
  ([r_data.c](../linuxdoom-1.10/r_data.c):458, 561-563) — this is a
  case where the caller wants precise, immediate control over the
  lifetime instead of letting the zone allocator decide, because it
  knows those lumps' contents are fully consumed at parse time and will
  never be looked at again in this form.
- `R_InitColormaps` (`r_data.c`:633-644) is the one outlier that doesn't
  use `W_CacheLumpNum`/`lumpcache` at all: it `Z_Malloc`s a `PU_STATIC`
  block itself, rounds the pointer up to a 256-byte boundary (so table
  lookups can use the low byte as a free index without needing to add an
  offset), and calls `W_ReadLump` directly to fill it — bypassing the
  lump cache/tagging story entirely because the light-level `COLORMAP`
  table is small, always needed, and needs a specific alignment the
  generic cache path doesn't provide.

### The full round-trip

Put together, the life cycle of, say, a wall patch lump looks like this:

1. First reference (e.g. building a composite texture): `W_CacheLumpNum`
   sees `lumpcache[lump] == NULL`, calls `Z_Malloc(size, PU_CACHE,
   &lumpcache[lump])`, and `W_ReadLump`s the bytes in from whichever WAD
   file's `handle` that lump's `lumpinfo` entry points at
   ([w_wad.c](../linuxdoom-1.10/w_wad.c):485-491). `Z_Malloc` stores
   `&lumpcache[lump]` as the block's `user` and writes the new block
   address into `*user`, i.e. into `lumpcache[lump]` itself
   ([z_zone.c](../linuxdoom-1.10/z_zone.c):267-272).
2. Later, some unrelated allocation (another texture, a sound effect, a
   new level's data) calls `Z_Malloc` and the scan-for-space loop walks
   over this patch's block. Since its tag is `PU_CACHE`
   (`>= PU_PURGELEVEL`), the loop unconditionally frees it right there
   ([z_zone.c](../linuxdoom-1.10/z_zone.c):232-240) — no LRU accounting,
   no "is this still needed" check, purely "it's marked reclaimable and
   we walked past it while looking for space."
3. `Z_Free` on that block sees `user` is a real pointer
   (`&lumpcache[lump]`, well above the `0x100` sentinel threshold) and
   does `*block->user = 0`, i.e. sets `lumpcache[lump] = NULL`
   ([z_zone.c](../linuxdoom-1.10/z_zone.c):132-139). The `lumpinfo`
   directory entry (name/offset/size/file handle) is untouched — only the
   cache pointer is cleared.
4. The next time anything calls `W_CacheLumpNum` on that same lump index
   (e.g. `R_GetColumn` needing that patch's column again), it sees
   `lumpcache[lump] == NULL` again and repeats step 1 from scratch,
   re-reading the same bytes off disk into a fresh block. From the
   caller's point of view this is transparent: it never knows whether it
   got a hit or a re-load, it just always gets a valid pointer back.

This is the entire point of the tag scheme from the caller's side: code
that wants a lump never has to know or care whether it's still resident.
It calls `W_CacheLumpName`/`W_CacheLumpNum` every time it needs the data,
tags it `PU_CACHE` (or whatever durability it actually needs), and lets
the zone allocator's uniform "evict anything purgeable when short on
space" policy — the *same* policy that reclaims composited textures,
precached sprites, and any other `PU_CACHE`/`PU_PURGELEVEL` data —
decide the actual working set at runtime. There's no separate cache
size limit, no separate cache-specific eviction code, and no cache
invalidation logic anywhere in `w_wad.c`: it's all downstream of one
generic heap that happens to know how to take memory back from blocks
that promised it was safe to do so.
