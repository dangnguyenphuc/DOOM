# DOOM's Software 3D Renderer

This is a line-level walkthrough of how linuxdoom-1.10 turns a player's
position and a BSP-partitioned map into 320×200 pixels, 35 times a second,
on 1993-class hardware with no FPU dependency and no 3D acceleration. It's
written for a reader who already knows how a modern GPU pipeline works
(model/view/projection matrices, a homogeneous divide, a per-pixel z-buffer,
programmable shaders) and wants to know what replaces each of those pieces
here.

The short answer, stated up front because it's the whole point of this
document: **there is no 4×4 matrix anywhere in this codebase.** There is no
matrix type at all — grep `m_fixed.h`, `tables.h`, `r_defs.h`, `d_player.h`;
the only numeric types involved in rendering are `fixed_t` (a 16.16
fixed-point integer, [m_fixed.h:38](../linuxdoom-1.10/m_fixed.h)) and
`angle_t` (a 32-bit "Binary Angle Measurement" where a full circle is
`0x100000000` and wraps for free on overflow,
[tables.h:68-78](../linuxdoom-1.10/tables.h)). What replaces the
view/projection matrix is a pair of *angle ↔ screen-column lookup tables*
built once from a fixed field of view, plus per-column scalar fixed-point
divides done as each wall/floor/sprite is drawn. Section 2 derives exactly
how that works, from the actual code in
[r_main.c](../linuxdoom-1.10/r_main.c). Related documents:
[game-loop-and-state-machine.md](game-loop-and-state-machine.md) covers where
`R_RenderPlayerView` sits in the frame loop, and
[resources-and-memory.md](resources-and-memory.md) covers how the WAD lumps
consumed here (textures, flats, `COLORMAP`) get into memory in the first
place.

## 1. Pipeline overview: one frame, top to bottom

`D_Display` calls `R_RenderPlayerView (&players[displayplayer])`
(`d_main.c:268`) once per displayed frame. The whole function is short
(`r_main.c:870-898`):

```c
void R_RenderPlayerView (player_t* player)
{
    R_SetupFrame (player);

    // Clear buffers.
    R_ClearClipSegs ();
    R_ClearDrawSegs ();
    R_ClearPlanes ();
    R_ClearSprites ();

    // The head node is the last node output.
    R_RenderBSPNode (numnodes-1);

    R_DrawPlanes ();
    R_DrawMasked ();
}
```

(`NetUpdate()` calls between stages are omitted above — they just let the
network layer drain packets between the expensive phases.) In prose, one
frame is:

1. **`R_SetupFrame`** (`r_main.c:830-863`) snapshots the player's `viewx`,
   `viewy`, `viewz`, `viewangle` into globals and precomputes `viewsin`/
   `viewcos` once for the whole frame.
2. **`R_RenderBSPNode`** (`r_bsp.c:552-578`) walks the level's BSP tree
   front-to-back from the eye. It doesn't draw pixels itself — for each
   subsector it reaches, it resolves that subsector's floor/ceiling
   `visplane_t` (`R_Subsector`, `r_bsp.c:497-543`), collects sprites for
   that sector (`R_AddSprites`), and for each wall seg either draws it
   immediately column-by-column (`R_StoreWallRange` → `R_RenderSegLoop`,
   in [r_segs.c](../linuxdoom-1.10/r_segs.c)) or discards it as occluded.
   Walls get drawn to the framebuffer *during* this walk; floors, ceilings,
   and sprites are only *recorded* (as `visplane_t`s and `vissprite_t`s) for
   later.
3. **`R_DrawPlanes`** (`r_plane.c:367-453`) — after the BSP walk finishes and
   every visplane knows its full horizontal extent — draws every floor and
   ceiling as horizontal pixel spans.
4. **`R_DrawMasked`** (`r_things.c:958-986`) draws every sprite (monsters,
   items, decorations), back-to-front by depth, clipped against the wall
   data gathered in step 2, then draws the player's own weapon sprite last
   as a flat 2D overlay.
5. None of the above touches real display hardware. Every draw call in
   steps 2-4 ultimately writes into `screens[0]`, a flat array of
   `SCREENWIDTH*SCREENHEIGHT` **palette-index bytes** — one byte per pixel,
   not RGB (`v_video.c:44`, allocated in `V_Init`, `v_video.c:482-493`).
   Later, `I_FinishUpdate` (`i_video.c:352-521`) hands that raw byte buffer
   to `XPutImage`/`XShmPutImage` as-is; the actual index→color mapping is a
   256-entry X11 `Colormap` uploaded once per palette change by
   `I_SetPalette`/`UploadNewPalette` (`i_video.c:538-585`), not per-pixel
   RGB conversion in the renderer.

So the one-line version of the pipeline is: **BSP walk (draws walls as it
goes, records floor/ceiling/sprite work) → flush recorded floors/ceilings as
spans → flush recorded sprites back-to-front → blit an 8-bit indexed
framebuffer through a hardware palette.** There is no separate "vertex
stage," no index buffer, no triangle rasterizer — the units of work are
*screen columns* (for walls and sprites) and *screen spans* (for floors and
ceilings), decided directly from BSP structure and angle arithmetic.

## 2. Where's the view matrix?

### The view state is five scalars, not a matrix

Everything the renderer knows about the camera for a frame is set in
`R_SetupFrame` (`r_main.c:830-863`) from five globals declared at
`r_main.c:75-82`:

```c
fixed_t   viewx;
fixed_t   viewy;
fixed_t   viewz;

angle_t   viewangle;

fixed_t   viewcos;
fixed_t   viewsin;
```

That's it: a 3D eye position, one yaw angle, and that angle's precomputed
sine/cosine (looked up once per frame from a table, not computed by an FPU
instruction — `viewsin = finesine[viewangle>>ANGLETOFINESHIFT]`,
`r_main.c:842-843`). There is no pitch and no roll field anywhere in this
struct or in any other rendering global — the vanilla renderer cannot look
up or down. That absence is load-bearing for section 5: it's *why* floors
and ceilings can be drawn as simple horizontal spans at all.

### Angles are table lookups, not trigonometry

`angle_t` is `unsigned` (`tables.h:78`); a full 360° turn is the full 32-bit
range, so `ANG90 = 0x40000000`, `ANG180 = 0x80000000`,
etc. (`tables.h:68-71`) and angle arithmetic wraps for free using normal
integer overflow. `R_PointToAngle` (`r_main.c:291-374`) — the `atan2`
equivalent — never calls `atan2`. It flips the input vector into the first
octant by sign/magnitude comparisons, divides the smaller component into
the larger via `SlopeDiv` (a scaled integer division into a 0-2048 "slope"
range, `tables.c:49-62`), and looks up the answer in a precomputed arctangent
table, `tantoangle[SLOPERANGE+1]` (`tables.c:1870`), before adding the right
90°/180°/270° octant offset. `finesine`/`finecosine` (`tables.c:584`,
`r_main.c:113`) and `finetangent` (`tables.c:67`) are the matching
precomputed sin/cos/tan tables, each `FINEANGLES = 8192` entries
(`tables.h:50`) covering the full circle at `ANGLETOFINESHIFT = 19`
resolution (`tables.h:55`) — i.e. `angle_t >> 19` turns a full-precision BAM
angle into a table index. This is the trigonometry layer that a modern
pipeline gets from `sinf`/`cosf`/matrix libraries; here it's baked into
static arrays generated once (see the `#if 0`-disabled `sin()`/`tan()` calls
still sitting in `R_InitTables`, `r_main.c:509-537`, that presumably
generated these tables offline).

### The FOV and the projection-plane distance: `R_InitTextureMapping`

`FIELDOFVIEW` is `2048` "fineangles" out of `FINEANGLES = 8192`
(`r_main.c:48`) — a fixed **90°** horizontal field of view, hard-coded, not
a parameter fed into a perspective matrix. `R_InitTextureMapping`
(`r_main.c:544-603`) is where that FOV becomes a screen-column mapping.
First it computes a focal length:

```c
focallength = FixedDiv (centerxfrac,
                finetangent[FINEANGLES/4+FIELDOFVIEW/2] );
```
(`r_main.c:557-558`)

`finetangent[FINEANGLES/4 + k]` holds `tan()` of the angle `k` fine-units
off dead-ahead (the table is biased by a quarter turn so index 0 is -90°,
per the comment at `r_main.c:107-110`). `FIELDOFVIEW/2 = 1024` fine-units is
half of the 90° FOV, i.e. 45°, and `tan(45°) = 1.0 = FRACUNIT` in fixed
point — so this line is exactly the textbook pinhole-camera relation
`focal_length = (screenWidth/2) / tan(hFOV/2)`, computed with one
fixed-point divide instead of a matrix, and it happens to reduce to
`focallength == centerxfrac` for a 90° FOV.

Then, for every possible view-relative fine angle `i` in `[0, FINEANGLES/2)`:

```c
t = FixedMul (finetangent[i], focallength);
t = (centerxfrac - t+FRACUNIT-1)>>FRACBITS;
...
viewangletox[i] = t;
```
(`r_main.c:560-577`, clamped to `[-1, viewwidth+1]` for angles outside the
screen)

`x = centerx - tan(angle)·focallength` is literally the perspective
projection of a ray at that angle onto the projection plane — the 1D analog
of a projection matrix's `x' = x/z`, done once, at table-build time, for
every angle the game will ever need. `viewangletox[FINEANGLES/2]` is then
inverted by brute-force scan into `xtoviewangle[SCREENWIDTH+1]`
(`r_main.c:579-588`): for each screen column `x`, find the smallest angle
index that maps to it. `clipangle = xtoviewangle[0]` (`r_main.c:602`) is
therefore exactly half the FOV in BAM units, and it's what `R_AddLine` and
`R_CheckBBox` use to test whether something is inside the view frustum at
all (section 3).

**This table pair is the entire "projection matrix."** Given a world-space
angle relative to the viewer, `viewangletox[]` gives the screen column
directly, with the tan()·focallength divide already baked in; given a
screen column, `xtoviewangle[]` gives back the world angle a ray through
that column travels at. `R_AddLine` uses exactly this to turn a wall seg's
two endpoints into two screen columns — no vertex is ever multiplied by a
matrix and clipped in homogeneous space:

```c
angle1 = (angle1+ANG90)>>ANGLETOFINESHIFT;
angle2 = (angle2+ANG90)>>ANGLETOFINESHIFT;
x1 = viewangletox[angle1];
x2 = viewangletox[angle2];
```
(`r_bsp.c:311-314`)

### Depth still needs a divide — it's just scalar, and it's per column

The angle tables place things left-right; they say nothing about how far
away something is, so they can't size it. Sizing is a second, independent
step: `projection` (set to `centerxfrac` in `R_ExecuteSetViewSize`,
`r_main.c:700`) is the scalar "focal length in projected units," and
`R_ScaleFromGlobalAngle` (`r_main.c:453-502`) turns a wall's perpendicular
distance into a scale factor with one `FixedDiv`:

```c
anglea = ANG90 + (visangle-viewangle);
angleb = ANG90 + (visangle-rw_normalangle);
sinea = finesine[anglea>>ANGLETOFINESHIFT];
sineb = finesine[angleb>>ANGLETOFINESHIFT];
num = FixedMul(projection,sineb)<<detailshift;
den = FixedMul(rw_distance,sinea);
...
scale = FixedDiv (num, den);
```
(`r_main.c:480-491`)

That's the entire "perspective divide" for a wall column: a law-of-sines
correction (because the ray to an off-center column isn't perpendicular to
the wall) folded into one `FixedDiv`, computed once per wall segment's two
screen-column endpoints and linearly interpolated (`rw_scalestep`) across
the columns in between (`R_StoreWallRange`, `r_segs.c:419-427`) — see
section 4. `R_ProjectSprite` does the same thing even more directly for a
single point, a sprite's origin:

```c
xscale = FixedDiv(projection, tz);
```
(`r_things.c:495`, where `tz` is the sprite's view-space depth — see below)

There is no per-vertex homogeneous coordinate, no `w` component, no clip
matrix. Every "how big/where vertically" question is answered by one
`FixedDiv` against a distance that was itself computed by table-driven
trigonometry, evaluated per column or per object rather than per vertex in
a shared pipeline.

### The one spot that looks like a view-matrix multiply

`R_ProjectSprite` (`r_things.c:452-604`) is the closest thing in the whole
codebase to a "transform into view space" step, and it's worth calling out
precisely so the "no matrix" claim doesn't overstate itself. To find a
sprite's depth and screen offset it rotates the thing's world-space offset
from the player by `-viewangle`:

```c
tr_x = thing->x - viewx;
tr_y = thing->y - viewy;

gxt = FixedMul(tr_x,viewcos);
gyt = -FixedMul(tr_y,viewsin);
tz = gxt-gyt;                    // depth

if (tz < MINZ)
    return;

xscale = FixedDiv(projection, tz);

gxt = -FixedMul(tr_x,viewsin);
gyt = FixedMul(tr_y,viewcos);
tx = -(gyt+gxt);                 // side offset
```
(`r_things.c:483-499`)

That is a genuine 2×2 rotation (four `FixedMul`s), and it *is* conceptually
a view-space transform. But it is not a stored matrix, it is not combined
with a separate projection matrix, and it is applied to exactly one point
per sprite (the object's origin) — never to a wall vertex, and never to a
batch of vertices through a shared pipeline stage. Walls and BSP geometry
never go through this transform at all; they're handled entirely by the
angle-table method above. It's an ad hoc scalar computation reused nowhere
else, not evidence of a general transform pipeline.

### Fixed-point arithmetic itself

All of the above runs on 16.16 fixed-point (`FRACBITS = 16`,
`FRACUNIT = 1<<16`, `m_fixed.h:35-36`). `FixedMul` widens both operands to
`long long` before multiplying and shifts back down (`m_fixed.c:43-49`) —
the standard trick to avoid overflow without an FPU. `FixedDiv`
(`m_fixed.c:57-65`) guards against overflow and delegates to `FixedDiv2`.
One genuinely surprising, code-verified detail: this portable C
`FixedDiv2` doesn't do an integer divide at all — it casts both operands to
`double`, divides, and casts back (`m_fixed.c:69-87`); a disabled `#if 0`
block right above it shows the "real" 64-bit-integer version that was
presumably swapped in on platforms with fast 32/32 divide (or in
hand-tuned assembly on the original DOS build). So the *design* is
scrupulously float-free (fixed-point storage, integer trig tables,
angle-table projection), but this particular portable fallback for one
division routine quietly leans on the C library's `double` support to get
there — worth knowing if you're tracing "is there really no floating point
in this build."

## 3. BSP traversal: front-to-back rendering with a 1D angular occlusion mask

`R_RenderBSPNode` (`r_bsp.c:552-578`) is short recursion over the level's
already-built (offline, by a level editor's node builder) binary space
partition:

```c
void R_RenderBSPNode (int bspnum)
{
    if (bspnum & NF_SUBSECTOR)
    {
        R_Subsector (bspnum == -1 ? 0 : bspnum & ~NF_SUBSECTOR);
        return;
    }
    bsp = &nodes[bspnum];
    side = R_PointOnSide (viewx, viewy, bsp);

    R_RenderBSPNode (bsp->children[side]);          // near side first
    if (R_CheckBBox (bsp->bbox[side^1]))
        R_RenderBSPNode (bsp->children[side^1]);    // far side, maybe
}
```

`R_PointOnSide` (`r_main.c:161-211`) decides which side of a node's
partition line the viewpoint is on. After a couple of axis-aligned
fast paths and a sign-bit shortcut (`r_main.c:172-199`), the general case is
exactly a 2D cross-product test, just spelled as two separate multiplies
instead of one subtraction:

```c
left  = FixedMul ( node->dy>>FRACBITS , dx );
right = FixedMul ( dy , node->dx>>FRACBITS );
if (right < left) return 0;   // front side
return 1;                     // back side
```
(`r_main.c:201-210`, `dx = x - node->x`, `dy = y - node->y`)

That sign comparison (`node->dx*dy - node->dy*dx`, in spirit) is "which side
of the partition line is the point on" — the entire BSP decision. Because
the near-side child is always recursed into first, subsectors are visited
strictly nearest-to-farthest from the eye, with no sorting step required —
the ordering is a structural property of walking the tree this way.

### `solidsegs`: a coverage mask over screen columns, not a depth buffer

The mechanism that makes front-to-back walking actually save work is
`solidsegs`, a small array of `cliprange_t{int first,last;}` covering
`[0, viewwidth)` screen columns (`r_bsp.c:80-93`, capped at `MAXSEGS = 32`
simultaneous ranges). `R_ClearClipSegs` (`r_bsp.c:245-252`) seeds it with
two sentinel "already covered" ranges bracketing the visible screen
(`-∞..-1` and `viewwidth..+∞`), so the visible columns start as one open
gap. As each opaque wall is processed, `R_ClipSolidWallSegment`
(`r_bsp.c:103-185`) merges its column range into this list — splitting,
extending, or coalescing existing entries — so the list always holds the
*currently known-solid* column ranges. `R_ClipPassWallSegment`
(`r_bsp.c:196-238`) does the equivalent test for see-through geometry
(two-sided lines with a window) without marking the columns solid.

Crucially, **`solidsegs` never stores a depth value.** It stores which
screen columns are already known to be completely covered by nearer, fully
opaque geometry. Because traversal order guarantees "nearer" == "already
drawn," a farther wall touching an already-solid column range is either
truncated to its still-visible fragment or discarded outright by the same
routine — there is no per-pixel compare against a stored depth, because
front-to-back order means the question "is this in front of what's already
there" is never asked; only "is this column already fully spoken for" is.
Since screen columns correspond monotonically to view angle (via
`xtoviewangle`), this is best understood as a **1D angular z-buffer across
the horizontal FOV** — one dimension, angle-indexed, boolean-ish
(covered/not), rather than a 2D per-pixel buffer of depth values.

`R_AddLine` (`r_bsp.c:259-356`) is the function that decides, for each seg
in a subsector, whether it's solid or a pass-through window, and feeds the
result to the clip lists above:

- Computes both endpoint angles via `R_PointToAngle`, and immediately
  backface-culls with `span = angle1 - angle2; if (span >= ANG180) return;`
  (`r_bsp.c:271-280`) — a line facing away from the viewer has its angle
  span wrap past 180° in BAM arithmetic.
- Clips the angle span against `clipangle` (`r_bsp.c:287-307`) — rejects or
  trims segs entirely or partially outside the [-clipangle, +clipangle]
  frustum built in section 2.
- Converts the (now frustum-clipped) endpoint angles to `x1`/`x2` screen
  columns via `viewangletox[]` (`r_bsp.c:311-314`) — the exact table lookup
  described in section 2, replacing any per-vertex projection math.
- Classifies the line: no back sector → `clipsolid`; back sector fully
  closes the opening (closed door) → `clipsolid`; floor/ceiling heights or
  textures differ (a "window", e.g. a low wall you can see over) →
  `clippass`; otherwise (identical floor/ceiling/light on both sides, no
  midtexture — a pure trigger line) → rejected outright, drawn as nothing
  (`r_bsp.c:320-355`).

### `R_CheckBBox`: pruning whole subtrees with the same machinery

Before recursing into a node's *far* child, `R_RenderBSPNode` calls
`R_CheckBBox` (`r_bsp.c:381-487`) on that child's bounding box. It projects
the two extreme corners of the box the same way `R_AddLine` projects a seg
(`R_PointToAngle`, frustum clip against `clipangle`, `viewangletox[]` to get
a screen-column span), then checks that span against `solidsegs`
(`r_bsp.c:462-486`): if the box's entire angular span already falls inside
one existing solid range, the whole subtree behind it is skipped without
visiting a single seg or subsector inside it. This is the payoff of the
1D-occlusion-mask design: culling is a handful of comparisons against a
32-entry array, not a depth test per pixel per candidate.

## 4. Wall rendering: a seg becomes a vertical strip of columns

Once `R_AddLine` has an `x1..x2` column range to draw, it calls
`R_ClipSolidWallSegment`/`R_ClipPassWallSegment`, which in turn call
`R_StoreWallRange (start, stop)` (`r_segs.c:374-745`) for each contiguous
visible fragment. `R_StoreWallRange` is the per-seg setup; the actual pixel
work is `R_RenderSegLoop` (`r_segs.c:206-364`), run once per column across
`[rw_x, rw_stopx)`.

**Setup** computes the seg's perpendicular distance from the viewer once:

```c
rw_normalangle = curline->angle + ANG90;
offsetangle = abs(rw_normalangle-rw_angle1);
if (offsetangle > ANG90) offsetangle = ANG90;
distangle = ANG90 - offsetangle;
hyp = R_PointToDist (curline->v1->x, curline->v1->y);
sineval = finesine[distangle>>ANGLETOFINESHIFT];
rw_distance = FixedMul (hyp, sineval);
```
(`r_segs.c:401-410`, where `R_PointToDist`, `r_main.c:391-418`, is itself
another table-driven `tantoangle`/`finesine` computation, not a `sqrt`)

...then computes the projected scale at the strip's two endpoint columns
via `R_ScaleFromGlobalAngle` (section 2) and derives a **linear step**
between them:

```c
ds_p->scale1 = rw_scale = R_ScaleFromGlobalAngle (viewangle + xtoviewangle[start]);
ds_p->scale2 = R_ScaleFromGlobalAngle (viewangle + xtoviewangle[stop]);
ds_p->scalestep = rw_scalestep = (ds_p->scale2 - rw_scale) / (stop-start);
```
(`r_segs.c:419-427`)

Scale is computed exactly (via the sine-ratio divide) only at the two ends
of the strip; every column strictly between them gets a *linearly
interpolated* scale (`rw_scale += rw_scalestep` each iteration,
`r_segs.c:360`) rather than a fresh divide — an approximation that trades a
little accuracy for one divide per wall instead of one per column.

**Per column**, `R_RenderSegLoop` does, in order:

1. **Vertical extent** in a small dedicated fixed-point format
   (`HEIGHTBITS = 12`, `r_segs.c:203-204`): `topfrac`/`bottomfrac` are
   truncated into integer screen rows `yl`/`yh` (`r_segs.c:222-246`), then
   stepped by `topstep`/`bottomstep` at the end of each column's iteration
   (`r_segs.c:360-362`) — the wall-height equivalent of the scale-based
   y-projection, again a per-column scalar step rather than a per-vertex
   divide.
2. **Floor/ceiling marking**: if this seg exposes a floor or ceiling plane
   (`markfloor`/`markceiling`, decided in `R_StoreWallRange` from whether
   the two sides' heights/textures/light match, `r_segs.c:537-567`), it
   records `floorplane->top[rw_x]`/`bottom[rw_x]` or the ceiling
   equivalent for this column (`r_segs.c:228-259`) — this is the handoff
   into the visplane system covered in section 5; no pixels are touched
   here yet.
3. **Texture column selection**, only if the seg is textured at all
   (`segtextured`, `r_segs.c:262-267`):
   ```c
   angle = (rw_centerangle + xtoviewangle[rw_x])>>ANGLETOFINESHIFT;
   texturecolumn = rw_offset-FixedMul(finetangent[angle],rw_distance);
   texturecolumn >>= FRACBITS;
   ```
   This is "how far along the wall, in texture units, does the ray through
   this screen column hit" — the wall's perpendicular distance times the
   tangent of this column's angle offset from the wall's own normal,
   offset by the wall's texture alignment (`rw_offset`, itself derived at
   `r_segs.c:619-635` from the seg's offset into its linedef plus the
   sidedef's texture offset).
4. **Lighting**, also per column and also a table index, not a shading
   equation:
   ```c
   index = rw_scale>>LIGHTSCALESHIFT;
   dc_colormap = walllights[index];
   ```
   (`r_segs.c:269-274`) — `walllights` was set once per seg in
   `R_StoreWallRange` to `scalelight[lightnum]`, where `lightnum` comes
   from the sector's `lightlevel` (bucketed by `LIGHTSEGSHIFT`) nudged ±1
   for perfectly horizontal/vertical walls (`r_segs.c:644-656`) — a cheap
   fake "wall orientation shading" trick, still table-driven. Full
   colormap mechanics are in section 7.
5. **Draw the tier(s)**: depending on whether this is a one-sided wall
   (`midtexture`) or a two-sided wall with any combination of
   `toptexture`/`bottomtexture`, it sets `dc_yl`/`dc_yh`/`dc_texturemid`/
   `dc_source` (via `R_GetColumn(texnum, texturecolumn)`,
   `r_data.c:382-401` — which resolves a texture number + column into a
   byte pointer, generating and caching a composited multi-patch column on
   first use, `r_data.c:228-289`) and calls `colfunc()` — `R_DrawColumn` or
   `R_DrawColumnLow`, section 7 — once per tier, per column
   (`r_segs.c:280-358`).

The reason walls are naturally column-oriented (vertical texture runs, one
scale value per column) rather than span-oriented is that a wall segment
lies in a single vertical plane: its perpendicular distance is
(approximately, via the linear step above) constant along the strip of
columns it covers, but varies continuously with screen row trivially — a
column of a wall texture is sampled at one texture-space `u` (the
`texturecolumn` above) for its whole height, stepped only in `v`
(`dc_iscale = 0xffffffffu / (unsigned)rw_scale`, `r_segs.c:276`, then walked
in `R_DrawColumn`). That's the opposite of a floor, covered next.

## 5. Floors and ceilings: visplanes and horizontal spans

### Why the axis flips

A wall is a *vertical* plane at roughly one distance per screen column, so
it's cheapest to walk vertically (one texture column, many rows). A floor
or ceiling is a *horizontal* plane, and — because this renderer has no
pitch (section 2) — its perpendicular distance from the eye depends only on
screen row, not on screen column: every pixel in a given horizontal screen
row that belongs to the same flat is the same distance away. So it's
cheapest to walk horizontally: one distance value serves an entire row
(span), and the texture has to be sampled in two axes (`u` and `v`) as that
span is walked, since the flat can be crossed at an arbitrary world-space
angle. This is stated directly in the source's own header comment for
`R_DrawSpan`: "flats are not stored by column (like walls), and the inner
loop has to step in texture space u and v" (`r_draw.c:493-498`).

### Recording: one visplane per (height, flat, light) combination

`R_Subsector` (`r_bsp.c:497-543`) decides, per subsector, which
`visplane_t` its floor and ceiling belong to — or `NULL` if the plane
can't be seen from here at all (floor above eye level, ceiling below eye
level and not sky, `r_bsp.c:516-533`):

```c
if (frontsector->floorheight < viewz)
    floorplane = R_FindPlane (frontsector->floorheight,
                               frontsector->floorpic,
                               frontsector->lightlevel);
```

`R_FindPlane` (`r_plane.c:217-259`) linearly scans the frame's
`visplanes[]` (capped at `MAXVISPLANES = 128`, `r_plane.c:52-53`) for one
whose `height`/`picnum`/`lightlevel` already match, reusing it if found —
this is the "merged by height+picnum+lightlevel" the source calls out —
so a single huge lake of floor spanning dozens of subsectors becomes *one*
visplane, not one per subsector. `R_CheckPlane` (`r_plane.c:262-324`) is
the complementary merge that happens per wall-column range
(`R_StoreWallRange` calls it at `r_segs.c:708-712`): it extends an
existing visplane's `[minx,maxx]` if the requested column range doesn't
overlap already-written columns, or — if it does overlap (meaning this is
a second, disjoint piece of the same logical flat, visible through a gap)
— clones a *new* visplane with the same height/pic/light so the two
pieces' per-column `top[]`/`bottom[]` arrays don't collide
(`r_plane.c:299-324`). A `visplane_t` (`r_defs.h:460-480`) is mostly two
`byte top[SCREENWIDTH]`/`bottom[SCREENWIDTH]` arrays: for each column in
its range, the inclusive screen-row span where that flat is visible,
written by the `markfloor`/`markceiling` logic in `R_RenderSegLoop`
(section 4, `r_segs.c:228-259`) as walls are drawn — no actual flat pixel
is touched during the BSP walk.

### Flushing: `R_DrawPlanes`, `R_MakeSpans`, `R_MapPlane`

After the whole BSP tree has been walked, `R_DrawPlanes`
(`r_plane.c:367-453`) does the real work, one visplane at a time. For each
column `x`
across the plane's range, `R_MakeSpans` (`r_plane.c:328-359`) compares this
column's `top[x]`/`bottom[x]` against the previous column's, and only emits
an actual `R_MapPlane` call when a run of columns' `top`/`bottom` values
stop matching — i.e. it batches maximal horizontal runs of columns sharing
identical vertical extent into single spans, instead of one call per
column.

`R_MapPlane (y, x1, x2)` (`r_plane.c:120-178`) is where a floor/ceiling
pixel row is actually projected — the direct floor/ceiling analog of
`R_ScaleFromGlobalAngle` for walls:

```c
distance = cacheddistance[y] = FixedMul (planeheight, yslope[y]);
ds_xstep = cachedxstep[y] = FixedMul (distance, basexscale);
ds_ystep = cachedystep[y] = FixedMul (distance, baseyscale);
...
length = FixedMul (distance, distscale[x1]);
angle = (viewangle + xtoviewangle[x1])>>ANGLETOFINESHIFT;
ds_xfrac =  viewx + FixedMul(finecosine[angle], length);
ds_yfrac = -viewy - FixedMul(finesine[angle], length);
```

`yslope[y]` (precomputed once per view-size change in
`R_ExecuteSetViewSize`, `r_main.c:730-735`, from how far row `y` is from
screen-center) converts a plane's height above/below the eye into a
per-row distance constant — this is the "how far away is this row of
floor" calculation, done once per row per unique plane height (cached in
`cachedheight[y]`, invalidated only when `planeheight` changes,
`r_plane.c:141-153`). `basexscale`/`baseyscale` (recomputed once per frame
in `R_ClearPlanes` from `viewangle`, `r_plane.c:203-208`) and
`distscale[x]` (a secant/`1/cos` correction for off-center columns,
precomputed in `R_ExecuteSetViewSize`, `r_main.c:737-741`) together give
the world-space starting point and per-column step for the flat's texture
coordinates. The inner pixel loop, `R_DrawSpan`, is covered in section 7.

### Sky: a wall-style column hack, not a plane at all

`R_DrawPlanes` special-cases `picnum == skyflatnum` (`r_plane.c:396-419`):
instead of `R_MapPlane`/spans, it draws the sky visplane as *columns*,
reusing `colfunc` (the wall column drawer) with a texture column selected
purely from view angle — `angle = (viewangle + xtoviewangle[x])
>>ANGLETOSKYSHIFT` — and always the brightest colormap
(`dc_colormap = colormaps`, i.e. row 0, ignoring sector light entirely).
That makes sense once you notice a sky "flat" isn't a horizontal plane at
a distance at all; it's meant to look infinitely far away and only varies
with which way you're facing, so it's addressed by angle like a
360°-wide wall texture, not by the height/distance math every other flat
uses.

## 6. Sprites: billboards clipped with the same occlusion data

A `vissprite_t` (`r_defs.h:375-409`) is a screen-space record for one
visible thing: `x1`/`x2` column range, `gx`/`gy`/`gz`/`gzt` (world position
and top/bottom height, kept for later silhouette comparisons), `scale`,
`xiscale` (negative if horizontally flipped), `texturemid`, and a
`colormap`.

`R_ProjectSprite` (`r_things.c:452-604`) builds one from a `mobj_t`. It's
the function quoted in section 2 for the rotate-into-view-space step
(`tz` = depth, `xscale = FixedDiv(projection, tz)`, `tx` = side offset);
after that:

- `if (abs(tx) > (tz<<2)) return;` (`r_things.c:502-503`) is a cheap
  side-of-frustum cull — done in view space, before any screen-column
  math, using a fixed slope threshold instead of comparing against
  `clipangle`.
- **Billboarding is not "face the camera" geometry — it's a table of 8
  pre-rendered rotation frames.** A monster's true facing angle is
  compared to the angle from the monster to the player, and one of up to
  8 pre-drawn sprite images is picked:
  ```c
  ang = R_PointToAngle (thing->x, thing->y);
  rot = (ang-thing->angle+(unsigned)(ANG45/2)*9)>>29;
  lump = sprframe->lump[rot];
  ```
  (`r_things.c:522-524`) — `>>29` extracts the top 3 bits of a BAM angle,
  i.e. one of 8 buckets of 45° each. The chosen patch is then always drawn
  as a flat, screen-aligned quad scaled uniformly by `xscale`
  (`r_things.c:535-560`) — genuine billboarding (the quad always faces the
  camera), but the *artwork* inside it fakes 3D rotation by lookup rather
  than by rotating any geometry.
- The sprite's screen edges are the same angle-table-free projection as
  everything else: `x1 = (centerxfrac + FixedMul(tx, xscale))>>FRACBITS`
  (`r_things.c:535-536`) — `tx` (a view-space offset) times `xscale` (the
  scalar perspective factor from `projection/tz`), not a matrix multiply.

**Depth sorting is painter's algorithm by `scale`, not a depth buffer.**
`R_SortVisSprites` (`r_things.c:787-835`) repeatedly pulls out the
remaining vissprite with the smallest `scale` (farthest away, since scale
∝ 1/distance) into a sorted list; `R_DrawMasked` then draws that list
front-to-... actually back-to-front (farthest first), so nearer sprites
painted later correctly overdraw farther ones (`r_things.c:958-975`).

**Clipping reuses the exact per-column occlusion arrays built while
drawing walls**, rather than any fresh depth test. Every `drawseg_t`
produced by `R_StoreWallRange` carries `sprtopclip`/`sprbottomclip` — a
snapshot of that wall's final `ceilingclip`/`floorclip` values, copied out
right after the wall was rendered (`r_segs.c:717-732`). `R_DrawSprite`
(`r_things.c:842-950`) walks every `drawseg_t` whose column range overlaps
the sprite's, and for each one decides — by comparing `ds->scale1`/
`ds->scale2` against `spr->scale` (with `R_PointOnSegSide` as a tiebreaker
for straddling cases, `r_things.c:886-895`) — whether that wall is nearer
than the sprite (in which case its stored clip array trims the sprite's
visible rows for those columns, `r_things.c:899-931`) or farther (in which
case the wall's masked midtexture, if any, gets drawn on top of the
sprite via `R_RenderMaskedSegRange` instead, `r_things.c:890-895`). This is
precisely "the same occlusion data" reused: no new geometric depth test is
performed for sprite-vs-wall, only a scale comparison against data already
computed while walls were rasterized.

Player weapon sprites (`R_DrawPSprite`/`R_DrawPlayerSprites`,
`r_things.c:646-776`) skip all of the above — fixed fractional screen scale
(`pspritescale`, set from the view size, `r_main.c:722-723`), unclipped by
any wall (`mfloorclip = screenheightarray; mceilingclip = negonearray;`,
`r_things.c:765-766`), drawn dead last. They're a 2D HUD overlay, not part
of the 3D scene at all.

## 7. Pixel writers and the "no shaders" lighting model

### The framebuffer is one byte per pixel, and addressing avoids multiplies

`screens[0]` (`v_video.c:44`) is `SCREENWIDTH*SCREENHEIGHT` raw palette-index
bytes. `R_InitBuffer` (`r_draw.c:696-720`) precomputes `ylookup[y]` (a row's
base pointer) and `columnofs[x]` once per view-size change so every pixel
write is `ylookup[y] + columnofs[x]` — a table lookup and an add, never a
`y*width+x` multiply per pixel.

### `R_DrawColumn`: the wall/sprite "shader"

```c
dest = ylookup[dc_yl] + columnofs[dc_x];
fracstep = dc_iscale;
frac = dc_texturemid + (dc_yl-centery)*fracstep;
do
{
    *dest = dc_colormap[dc_source[(frac>>FRACBITS)&127]];
    dest += SCREENWIDTH;
    frac += fracstep;
} while (count--);
```
(`r_draw.c:105-148`, count/setup lines omitted)

`dc_iscale` is a reciprocal scale — `0xffffffffu / (unsigned)rw_scale`
(`r_segs.c:276`) — i.e. the texture-space step per screen pixel; `frac` is
walked linearly down the column (a DDA, as the source's own comment calls
it, `r_draw.c:135-137`). Each pixel is exactly one texture byte fetch
(`dc_source[...]`, masked `&127` since no wall texture column exceeds 128px)
remapped through **one** already-selected 256-entry table (`dc_colormap`)
and stored. `R_DrawColumnLow` (`r_draw.c:211-253`) is the same loop writing
two adjacent columns for low-detail mode; `R_DrawTranslatedColumn`
(`r_draw.c:385-447`) adds one more table indirection (`dc_translation`) for
palette-swapped enemies (e.g. the grey/brown/red Baron-of-Hell recolors,
`R_InitTranslationTables`, `r_draw.c:459-483`). There is no arithmetic
lighting formula anywhere in this loop — the entire "shading" decision was
made once, before the loop started, when `dc_colormap` was assigned.

### `R_DrawSpan`: the same idea in two texture axes

```c
spot = ((yfrac>>(16-6))&(63*64)) + ((xfrac>>16)&63);
*dest++ = ds_colormap[ds_source[spot]];
xfrac += ds_xstep;
yfrac += ds_ystep;
```
(`r_draw.c:520-563`, inside the per-pixel loop)

Flats are always 64×64, a power of two, so both texture axes wrap with a
plain bitmask (`&63`) instead of a modulo, and `spot` folds the 2D
`(u,v)` lookup into one 1D index into the 64×64 tile. Otherwise it's the
identical shape as `R_DrawColumn`: one texel fetch, one colormap remap, one
store, per pixel.

### The colormap system: precomputed tables, not a shading equation

`lighttable_t` is, quite literally, `typedef byte lighttable_t;`
(`r_defs.h:314`) — a "colormap" is nothing more than a pointer into a
256-byte slice of one big table. That table, `colormaps`, is the raw
`COLORMAP` WAD lump loaded byte-for-byte in `R_InitColormaps`
(`r_data.c:633-644`): `NUMCOLORMAPS = 32` (`r_main.h:87`) rows of 256 bytes,
each row a full remap of the 256-color palette to a darker version of
itself, authored offline (by id's tools, from the master `PLAYPAL`) rather
than computed at runtime. "Shading" a pixel is never more than picking
*which precomputed row* to index through:

- **Walls**: `scalelight[LIGHTLEVELS][MAXLIGHTSCALE]`
  (`LIGHTLEVELS=16`, `MAXLIGHTSCALE=48`, `r_main.h:69-72`) is indexed by
  the sector's light level (bucketed `>>LIGHTSEGSHIFT`, i.e. `>>4`) and the
  wall's projected scale (bucketed `>>LIGHTSCALESHIFT`, i.e. `>>12`) —
  scale stands in for distance here, since scale ∝ 1/distance
  (`r_segs.c:269-274`, `r_segs.c:644-656`).
- **Sprites**: the same `scalelight[]` table, indexed by the sprite's own
  `xscale` (`r_things.c:597-602`).
- **Floors/ceilings**: `zlight[LIGHTLEVELS][MAXLIGHTZ]`
  (`MAXLIGHTZ=128`, `r_main.h:74-75`) indexed by the plane pixel's actual
  computed `distance` (bucketed `>>LIGHTZSHIFT`, i.e. `>>20`,
  `r_plane.c:163-169`) rather than a scale value, since `R_MapPlane` already
  has a true per-row distance on hand.

Both tables are entirely precomputed — `scalelight[]` in
`R_ExecuteSetViewSize` (`r_main.c:743-761`) whenever the view size changes,
`zlight[]` once in `R_InitLightTables` (`r_main.c:614-642`) — and every
entry is nothing but a pointer arithmetic expression, `colormaps +
level*256`. At render time, choosing a colormap is one or two bucketed
array indexes done **once per wall column, once per span, or once per
sprite** — never once per pixel. This is the entire answer to "how does a
1993 engine fake distance-based shading without a pixel shader": the
darkening was computed once, offline, into 32 palette variants, and the
renderer's only per-primitive job is picking which variant applies, via
integer bucketing of a value (scale or distance) it already needed to
compute for projection anyway.

A few special cases confirm the same pattern rather than breaking it: the
sky always uses `colormaps` directly (row 0, full bright,
`r_plane.c:400-404`); `MF_FULLBRIGHT` sprite frames and the player's
light-amplification/invulnerability powerups likewise substitute a single
fixed colormap for the whole frame (`fixedcolormap`, set once in
`R_SetupFrame`, `r_main.c:847-859`, checked before any of the bucketed
lookups above run); and the Spectre/invisibility "fuzz" effect
(`R_DrawFuzzColumn`, `r_draw.c:285-368`) isn't lighting math at all — it
re-reads already-drawn *neighboring* framebuffer bytes
(`dest[fuzzoffset[fuzzpos]]`) through one fixed dim colormap row
(`colormaps[6*256+...]`), a framebuffer post-process trick layered on top
of whatever was drawn underneath.

## 8. Contrast with a modern matrix/GPU pipeline

- **No model/view/projection matrices, ever.** Geometry is never
  transformed into clip space and rasterized as triangles. The BSP walk
  converts each wall seg's two endpoint *angles* (via an arctangent
  lookup, `R_PointToAngle`) directly into two screen *columns* through a
  table (`viewangletox[]`) built once from a fixed 90° FOV and a
  fixed-point tangent table (`R_InitTextureMapping`, section 2). The
  perspective divide is baked into that table at startup, not recomputed
  as a matrix-vector multiply per vertex per frame.
- **No 2D per-pixel depth buffer.** Visibility is solved once per screen
  column by the BSP's inherent front-to-back order plus a 32-entry
  `solidsegs` list of already-opaque column ranges (section 3) — a 1D
  angular coverage mask, checked with integer comparisons, not a z-buffer
  compare-and-write per pixel. Sprites reuse the very same per-column
  clip data captured while walls were drawn (section 6) instead of a
  fresh depth test against anything.
- **No floating point, no shaders.** Every coordinate is a 16.16
  fixed-point integer (`m_fixed.h`); every trig call is a table lookup
  (`tables.c`); "lighting" is an index into one of 32 offline-precomputed
  256-byte palette-remap tables, selected once per wall column / span /
  sprite by bucketing a scale-or-distance value the renderer already
  needed for projection (`R_InitLightTables`,
  `R_ExecuteSetViewSize`) — never a per-pixel shading equation.
- **Output is always paletted, never RGB.** The "framebuffer" is one byte
  per pixel end to end; color only exists as a 256-entry hardware palette
  uploaded once per change (`I_SetPalette`/`UploadNewPalette`,
  `i_video.c:538-585`). There's no blending, no alpha, no linear color
  space anywhere in the path from `dc_source[...]` to the display.
