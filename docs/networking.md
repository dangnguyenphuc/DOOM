# DOOM Multiplayer Networking

This repository actually contains **two unrelated network stacks**, and it's
easy to conflate them because they share vocabulary (`doomcom`, `doomdata_t`,
`ticdup`, `CMD_SEND`/`CMD_GET`). Only one of them is wired into anything you
can build here:

- **Mechanism A — direct UDP** (
  [linuxdoom-1.10/i_net.c](../linuxdoom-1.10/i_net.c),
  [linuxdoom-1.10/d_net.c](../linuxdoom-1.10/d_net.c),
  [linuxdoom-1.10/d_net.h](../linuxdoom-1.10/d_net.h)) is what the buildable
  Linux engine actually uses. It opens a raw UDP socket per remote node and
  talks directly, with no external helper process.
- **Mechanism B — the external-driver protocol** (
  [ipx/](../ipx), [sersrc/](../sersrc)) is the historical DOS-era contract
  between `DOOM.EXE` and a separate network driver executable (`IPXSETUP.EXE`
  for LAN play over Novell IPX, `SERSETUP.EXE` for null-modem/dial-up serial
  play). `DOOM.EXE` itself was never released — per the top-level
  [README.TXT](../README.TXT), only the Linux port's source could legally be
  published, because the DOS build depended on a licensed sound library. The
  `ipx/` and `sersrc/` trees here are companion driver source kept for
  reference/portability inspiration, not something the Linux build ever
  calls: [linuxdoom-1.10/Makefile](../linuxdoom-1.10/Makefile) contains no
  reference to `ipx/` or `sersrc/` at all, and neither directory builds into
  `linux/linuxxdoom`. Each historically built its own separate DOS `.EXE`.

Both mechanisms sit underneath the *same* higher-level idea — a
`doomcom`/`doomdata` "mailbox" carrying `ticcmd_t` streams — but the transport
and process model underneath are completely different, and the two are not
interchangeable or bridgeable as implemented here.

## Mechanism A: UDP sockets in linuxdoom-1.10

### Launch convention

Network play is requested with a single command-line switch, parsed in
`I_InitNetwork` at [i_net.c:244-332](../linuxdoom-1.10/i_net.c#L244-L332):

```
-net <consoleplayer> <host> <host> ...
```

- If `-net` is absent, `I_InitNetwork` sets `netgame = false`,
  `doomcom->numplayers = doomcom->numnodes = 1`, and returns — single-player
  ([i_net.c:281-291](../linuxdoom-1.10/i_net.c#L281-L291)).
- Otherwise `doomcom->consoleplayer = myargv[i+1][0]-'1'`
  ([i_net.c:298](../linuxdoom-1.10/i_net.c#L298)) — note this is `argv[0]`
  digit arithmetic, so it only works for single-digit player numbers 1-9,
  fitting `MAXNETNODES` (8, [d_net.h:45](../linuxdoom-1.10/d_net.h#L45)).
- Every following argument up to the next `-` flag is a remote host, resolved
  either as a dotted address prefixed with `.` (`inet_addr`) or a hostname
  (`gethostbyname`), and stashed in `sendaddress[doomcom->numnodes++]`
  ([i_net.c:303-321](../linuxdoom-1.10/i_net.c#L303-L321)).
- `-dup <n>` sets `doomcom->ticdup` (1-9,
  [i_net.c:255-263](../linuxdoom-1.10/i_net.c#L255-L263)), `-extratic` sets
  `doomcom->extratics` ([i_net.c:267-270](../linuxdoom-1.10/i_net.c#L267-L270)),
  and `-port <n>` overrides the default UDP port,
  `IPPORT_USERRESERVED + 0x1d` ([i_net.c:76](../linuxdoom-1.10/i_net.c#L76),
  [i_net.c:272-277](../linuxdoom-1.10/i_net.c#L272-L277)).

So a 2-player game is launched as two independent processes, each with its
own view of "the other host(s)": `linuxxdoom -net 1 hostB` on host A and
`linuxxdoom -net 2 hostA` on host B. Every node effectively runs its own
tiny "driver" (this same UDP code) in-process — there's no separate
setup/arbitration binary the way Mechanism B has one.

### Per-node UDP sockets

`I_InitNetwork` opens exactly two sockets, both `PF_INET`/`SOCK_DGRAM` via
`UDPsocket` ([i_net.c:90-100](../linuxdoom-1.10/i_net.c#L90-L100)):

- `insocket`, bound to the local `DOOMPORT` with `BindToLocalPort`
  ([i_net.c:105-121](../linuxdoom-1.10/i_net.c#L105-L121)) and set
  non-blocking via `ioctl(..., FIONBIO, ...)`
  ([i_net.c:327-329](../linuxdoom-1.10/i_net.c#L327-L329)).
- `sendsocket`, unbound, used only as the source socket for `sendto`
  ([i_net.c:331](../linuxdoom-1.10/i_net.c#L331)).

There is one address table, `sendaddress[MAXNETNODES]`
([i_net.c:81](../linuxdoom-1.10/i_net.c#L81)), not one socket per peer — all
sends and receives multiplex through the single `sendsocket`/`insocket` pair,
addressed per-packet by `sockaddr_in`. `PacketGet` identifies which remote
node a datagram came from by linearly scanning `sendaddress[]` for a matching
source IP ([i_net.c:187-197](../linuxdoom-1.10/i_net.c#L187-L197)); a packet
from an unrecognized address is treated as `doomcom->remotenode = -1` ("no
packet").

### Wire format vs. in-memory buffer, and byte-swapping

`i_net.c` defines its own `ntohl`/`ntohs`/`htonl`/`htons` macros at the top
of the file ([i_net.c:55-66](../linuxdoom-1.10/i_net.c#L55-L66)) — "for some
odd reason," per the file's own comment — rather than using the ones from
`<netinet/in.h>` that it also includes. These always byte-swap
unconditionally; they don't check host endianness, so the encoding is fixed
regardless of what machine it runs on.

The struct that actually goes on the wire is a local stack variable,
`doomdata_t sw`, built field-by-field in `PacketSend`
([i_net.c:127-155](../linuxdoom-1.10/i_net.c#L127-L155)) and decoded the same
way in `PacketGet` ([i_net.c:161-218](../linuxdoom-1.10/i_net.c#L161-L218)).
This is deliberately *not* just a `memcpy` of the in-memory `netbuffer`
(`doomdata_t* netbuffer`, pointing inside `doomcom->data` — see
[d_net.c:44-45](../linuxdoom-1.10/d_net.c#L44-L45) and
[d_net.c:572](../linuxdoom-1.10/d_net.c#L572)): the 32-bit `checksum` and the
16-bit `angleturn`/`consistancy` fields inside each `ticcmd_t` are
byte-swapped going in and out; the single-byte fields
(`retransmitfrom`, `starttic`, `player`, `numtics`,
`forwardmove`/`sidemove`/`chatchar`/`buttons` inside each `ticcmd_t`) are
copied verbatim since a byte has no endianness. So `doomdata_t` names two
things at once: the wire-format struct copied into/out of `sw`, and the
in-memory struct pointed to by `netbuffer` living inside `doomcom->data` —
same layout, different byte order.

### `doomcom_t`/`doomdata_t` layout (Linux build)

Defined in [d_net.h:62-127](../linuxdoom-1.10/d_net.h#L62-L127):

```c
typedef struct {
    unsigned  checksum;         // high bit is retransmit request
    byte      retransmitfrom;   // only valid if NCMD_RETRANSMIT
    byte      starttic;
    byte      player;
    byte      numtics;
    ticcmd_t  cmds[BACKUPTICS]; // BACKUPTICS = 12
} doomdata_t;

typedef struct {
    long  id;                   // DOOMCOM_ID
    short intnum, command, remotenode, datalength;
    short numnodes, ticdup, extratics, deathmatch;
    short savegame, episode, map, skill;
    short consoleplayer, numplayers;
    short angleoffset, drone;
    doomdata_t data;             // <-- typed, embedded struct
} doomcom_t;
```

The field list up through `drone` is identical, member-for-member, to the
DOS-side `doomcom_t` in [ipx/DOOMNET.H](../ipx/DOOMNET.H) and
[sersrc/DOOMNET.H](../sersrc/DOOMNET.H) — this is a real shared heritage.
**The payload field is where they diverge**, and it's a meaningful
difference, not a cosmetic one: here `data` is a concretely-typed
`doomdata_t` (checksum + 4 header bytes + up to `BACKUPTICS` `ticcmd_t`
entries, on the order of 100 bytes) embedded directly in the struct. See
[Mechanism B](#mechanism-b-the-dos-external-driver-protocol-ipx-sersrc)
below for how the DOS side's `data` field differs (`char data[512]`, opaque
to the driver).

### The lockstep model: no world-state replication

DOOM's network model transmits **inputs, not state**. Every node runs a
bit-for-bit identical simulation, driven by an identical stream of every
player's `ticcmd_t` (defined in
[d_ticcmd.h:36-44](../linuxdoom-1.10/d_ticcmd.h#L36-L44): forward/side move,
angle turn, buttons, chat char, plus the `consistancy` field described
below). No position, health, or object state is ever put on the wire —
only the small per-tic input packet each node produces for its own local
player. As long as every node consumes the same `ticcmd_t` for the same
player on the same `gametic`, every node's game world evolves identically
without any explicit synchronization of world state.

The core send/receive path:

- `NetUpdate` ([d_net.c:368-446](../linuxdoom-1.10/d_net.c#L368-L446)) —
  called every frame. It samples local input into `localcmds[]` via
  `G_BuildTiccmd` (capped so `maketic` can't run more than
  `BACKUPTICS/2-1` tics ahead — [d_net.c:404](../linuxdoom-1.10/d_net.c#L404)),
  then for each in-game node builds a `netbuffer` packet with a range of
  tics (`starttic`..`starttic+numtics`, pulled from `localcmds[]`) and sends
  it via `HSendPacket` ([d_net.c:142-186](../linuxdoom-1.10/d_net.c#L142-L186)),
  which sets `doomcom->command = CMD_SEND` and calls `I_NetCmd()`
  ([i_net.c:335-347](../linuxdoom-1.10/i_net.c#L335-L347)), which dispatches
  to `PacketSend`. It then calls `GetPackets`
  ([d_net.c:261-358](../linuxdoom-1.10/d_net.c#L261-L358)) to drain incoming
  packets from every node into `netcmds[player][tic % BACKUPTICS]`.
- `TryRunTics` ([d_net.c:636-767](../linuxdoom-1.10/d_net.c#L636-L767)) —
  called once per displayed frame from the main loop. It computes
  `availabletics` as `lowtic - gametic/ticdup`, where `lowtic` is the
  minimum of `nettics[i]` (the highest tic received so far) across all
  in-game nodes ([d_net.c:655-666](../linuxdoom-1.10/d_net.c#L655-L666)) —
  i.e., it can never simulate past the slowest node it's heard from. It
  picks a tic count to run this frame from `realtics` (wall-clock elapsed
  tics) vs. `availabletics`, then spins calling `NetUpdate` in a wait loop
  ([d_net.c:715-733](../linuxdoom-1.10/d_net.c#L715-L733)) if it doesn't yet
  have enough tics from every node, before finally calling `G_Ticker` the
  chosen number of times ([d_net.c:736-766](../linuxdoom-1.10/d_net.c#L736-L766)).
  This is the pacing mechanism that keeps every node in lockstep: a node
  that's running ahead blocks in that wait loop until the slowest peer
  catches up, rather than simulating tics it doesn't have real input for
  yet.

### `ticdup` and `extratics`

Both exist to make the lockstep model tolerate slow links without letting
any one node simulate un-acknowledged tics:

- **`ticdup`** ([d_net.h:99](../linuxdoom-1.10/d_net.h#L99), set via `-dup`)
  duplicates each locally-built `ticcmd_t` across `ticdup` real engine tics
  instead of sampling a fresh one every tic — `gametic/ticdup` is used
  everywhere as the "logical" tic counter for network purposes
  ([d_net.c:377](../linuxdoom-1.10/d_net.c#L377),
  [d_net.c:648](../linuxdoom-1.10/d_net.c#L648)), and in `TryRunTics`
  duplicated sub-tics have their `chatchar` and any `BT_SPECIAL` button
  cleared ([d_net.c:748-763](../linuxdoom-1.10/d_net.c#L748-L763)) so a menu
  action or chat keystroke isn't replayed multiple times. This trades input
  granularity (35 Hz down to 35/`ticdup` Hz of distinct input samples) for
  fewer packets per second on slow connections.
- **`extratics`** ([d_net.h:101](../linuxdoom-1.10/d_net.h#L101), set via
  `-extratic`) makes `NetUpdate` include one extra already-acknowledged tic
  of backup history in every outgoing packet
  (`resendto[i] = maketic - doomcom->extratics` at
  [d_net.c:425](../linuxdoom-1.10/d_net.c#L425)), so a peer that drops a
  single packet is more likely to already have the tic redundantly from the
  next packet instead of needing an explicit resend round-trip.

Missing tics are also handled reactively: `GetPackets` sets
`remoteresend[netnode] = true` when it sees a gap
([d_net.c:328-338](../linuxdoom-1.10/d_net.c#L328-L338)), which causes the
next `NetUpdate` to stamp the outgoing packet with `NCMD_RETRANSMIT` and a
`retransmitfrom` tic number ([d_net.c:431-435](../linuxdoom-1.10/d_net.c#L431-L435)),
and the receiving node's `GetPackets` reads that back into
`resendto[netnode]` to know where to resume sending from
([d_net.c:304-311](../linuxdoom-1.10/d_net.c#L304-L311)).

### The `consistancy` field: desync detection

`ticcmd_t.consistancy` ([d_ticcmd.h:41](../linuxdoom-1.10/d_ticcmd.h#L41)) is
a per-tic, per-player checksum used to catch simulation divergence
("desyncs") — not a checksum of the packet itself. It's populated and
checked entirely in [g_game.c](../linuxdoom-1.10/g_game.c):

- A module-level ring buffer `short consistancy[MAXPLAYERS][BACKUPTICS]`
  is declared at [g_game.c:140](../linuxdoom-1.10/g_game.c#L140).
- After a node locally simulates tic `buf` for player `i` in `G_Ticker`, it
  records that player's actual state into the ring buffer: `players[i].mo->x`
  if the player has a live map object, otherwise `rndindex` (the RNG index)
  as a fallback — [g_game.c:689-692](../linuxdoom-1.10/g_game.c#L689-L692).
  This runs for **every** in-game player, using each node's own local
  simulation of that player, not just the console player.
- `G_BuildTiccmd`, when building the *local* console player's outgoing
  `ticcmd_t` for a future tic, stamps
  `cmd->consistancy = consistancy[consoleplayer][maketic % BACKUPTICS]`
  ([g_game.c:252-253](../linuxdoom-1.10/g_game.c#L252-L253)) — i.e., it
  attaches "here is what my own simulation computed for my own position,
  `BACKUPTICS` tics ago" to the outgoing input packet. That value then
  travels to every other node as part of the normal `ticcmd_t` stream.
- When a remote node later executes that same tic for that player (reading
  the `ticcmd_t` back out of `netcmds[i][buf]`), it compares the incoming
  `cmd->consistancy` against its own locally-computed
  `consistancy[i][buf]` for that player at that tic
  ([g_game.c:683-688](../linuxdoom-1.10/g_game.c#L683-L688)). A mismatch
  means the two nodes' simulations disagree about where player `i` was at
  that tic — a desync — and it's fatal:
  `I_Error("consistency failure (%i should be %i)", ...)`.

Because every node simulates every player identically off the same
`ticcmd_t` stream, `consistancy` is effectively each player's own machine
periodically attesting to its own simulated state, letting every other node
catch a divergence a full `BACKUPTICS` (12) tics after it happens, rather
than silently drifting.

Worth flagging separately: `doomdata_t.checksum`
([d_net.h:65](../linuxdoom-1.10/d_net.h#L65)) is a *different*, packet-level
checksum computed by `NetbufferChecksum`
([d_net.c:98-115](../linuxdoom-1.10/d_net.c#L98-L115)) and checked in
`HGetPacket` ([d_net.c:221-226](../linuxdoom-1.10/d_net.c#L221-L226)) to
reject malformed/corrupt packets before they're even parsed. On this
`NORMALUNIX` (Linux) build, however, that function is stubbed to always
`return 0` — see the `#ifdef NORMALUNIX` /
`// byte order problems` comment at
[d_net.c:106-108](../linuxdoom-1.10/d_net.c#L106-L108) — so packet-level
checksumming is effectively disabled here, and `consistancy` is the
desync check that actually does work on this build.

## Mechanism B: the DOS external-driver protocol (`ipx/`, `sersrc/`)

### Shared `doomcom_t`/`doomdata_t` contract

[ipx/DOOMNET.H](../ipx/DOOMNET.H) and [sersrc/DOOMNET.H](../sersrc/DOOMNET.H)
define byte-for-byte identical `doomcom_t` structs (down to comments), and
they match the Linux `doomcom_t` field-for-field through `drone`:

```c
typedef struct {
    long  id;                // DOOMCOM_ID (0x12345678)
    short intnum;            // DOOM executes an int to send commands
    short command;           // CMD_SEND or CMD_GET
    short remotenode;        // dest for send, set by get (-1 = no packet)
    short datalength;        // bytes in doomdata to be sent / bytes read
    short numnodes, ticdup, extratics, deathmatch;
    short savegame, episode, map, skill;
    short consoleplayer, numplayers, angleoffset, drone;
    char  data[512];         // <-- opaque, untyped buffer
} doomcom_t;
```

The decisive difference from the Linux build's `doomcom_t` is the payload:
here it's a flat `char data[512]`, not a typed `doomdata_t data`. And
tellingly, `ipx/IPXNET.H` defines its *own* `doomdata_t` as
`typedef struct { char private[512]; } doomdata_t;`
([ipx/IPXNET.H:4-7](../ipx/IPXNET.H#L4-L7)) — an intentionally opaque
512-byte blob the driver never looks inside. Neither `ipx/` nor `sersrc/`
anywhere defines (or references) the `checksum`/`retransmitfrom`/`starttic`/
`numtics`/`cmds[]` layout that the Linux `doomdata_t` has, nor `ticcmd_t`, nor
`BACKUPTICS` — confirmed by grepping both directories for those symbols.
That's consistent with the driver's job: it moves exactly `datalength`
raw bytes between `DOOM.EXE`'s memory and the wire, without needing to
understand what's inside them. The real DOS `DOOM.EXE` (not present in this
repo) would have been the only party that interpreted those bytes as ticcmds
— it presumably shared the same `doomdata_t` layout now visible in
[linuxdoom-1.10/d_net.h](../linuxdoom-1.10/d_net.h), since Bernd Kreimeier's
Linux port was cut from the same original source tree.

The one place the drivers *do* interpret `data` themselves is before the
game starts: during node discovery, `ipx/IPXSETUP.C`'s `LookForNodes`
casts `&doomcom.data` to a `setupdata_t*` (`gameid`/`drone`/`nodesfound`/
`nodeswanted`, [ipx/IPXNET.H:17-23](../ipx/IPXNET.H#L17-L23)) — see
[ipx/IPXSETUP.C:131-132](../ipx/IPXSETUP.C#L131-L132) — reusing the same
buffer for the driver's own bookkeeping protocol ("`setupdata_t` is used as
`doomdata_t` during setup", per the header comment) before `DOOM.EXE` is
even launched.

`command` is one of ([ipx/DOOMNET.H:14-15](../ipx/DOOMNET.H#L14-L15)):

```c
#define CMD_SEND 1
#define CMD_GET  2
```

confirmed exercised by both drivers' `NetISR` handlers —
[ipx/IPXSETUP.C:85-96](../ipx/IPXSETUP.C#L85-L96) calls `SendPacket`/
`GetPacket` over IPX, and
[sersrc/SERSETUP.C:212-234](../sersrc/SERSETUP.C#L212-L234) calls
`WritePacket`/`ReadPacket` over the serial port — exactly mirroring
`I_NetCmd`'s `CMD_SEND`/`CMD_GET` dispatch in the Linux build
([i_net.c:335-347](../linuxdoom-1.10/i_net.c#L335-L347)). This is clearly
the same abstraction reused across a socket transport (Linux/UDP), a LAN
transport (IPX), and a point-to-point transport (serial/modem).

### Why an external driver + shared struct + interrupt

The design lets one `DOOM.EXE` binary support IPX LAN play, serial/modem
play, or (per the Linux port) UDP play, without `DOOM.EXE` itself
containing any transport-specific code: `DOOM.EXE` only ever reads and
writes the generic `doomcom_t` mailbox and invokes one interrupt number to
hand control to whatever driver is listening on it. Swapping "IPX" for
"serial" is just running a different driver executable ahead of `DOOM.EXE`
with no changes to `DOOM.EXE` required — the same pattern the Linux port's
`i_net.c` reimplements as native, in-process UDP code instead of an
external driver.

### The handshake mechanism: what the driver source shows, and what it can't confirm

The actual `DOOM.EXE` side of this handshake is not in this repository —
only the driver programs are — so the following is reconstructed from the
driver side, and flagged where it's inference rather than direct evidence.

**Confirmed directly from source** (`ipx/DOOMNET.C`'s and
`sersrc/DOOMNET.C`'s near-identical `LaunchDOOM` —
[ipx/DOOMNET.C:40-73](../ipx/DOOMNET.C#L40-L73),
[sersrc/DOOMNET.C:65-124](../sersrc/DOOMNET.C#L65-L124)):

1. **The driver runs first, as its own program**, and does its own network
   setup and peer discovery *before* `DOOM.EXE` exists as a process — e.g.
   `ipx/IPXSETUP.C`'s `main()` calls `InitNetwork()` (opens an IPX socket),
   then `LookForNodes()`, then `LaunchDOOM()`
   ([ipx/IPXSETUP.C:404-410](../ipx/IPXSETUP.C#L404-L410)). `LookForNodes`
   itself broadcasts and waits until it's heard from `numnetnodes` peers,
   then computes `consoleplayer`/`numplayers` by comparing network addresses
   ([ipx/IPXSETUP.C:112-253](../ipx/IPXSETUP.C#L112-L253), the
   `consoleplayer`/`numplayers` assignment itself at
   [ipx/IPXSETUP.C:249-252](../ipx/IPXSETUP.C#L249-L252)), and
   `sersrc/SERSETUP.C`'s `main()` dials/answers a modem or waits on a
   direct connection and runs a `Connect()` handshake that exchanges a
   random ID string to decide who is player 0 vs. 1
   ([sersrc/SERSETUP.C:248-355](../sersrc/SERSETUP.C#L248-L355)).
2. **A DOS software interrupt vector is hooked to the driver's own ISR.**
   The driver picks an unused vector by scanning `0x60`-`0x66` for one whose
   vector currently points at a bare `IRET` (`0xcf`) opcode — i.e., unused —
   unless overridden with `-vector` ([ipx/IPXSETUP.C:383-395](../ipx/IPXSETUP.C#L383-L395),
   [sersrc/DOOMNET.C:83-96](../sersrc/DOOMNET.C#L83-L96)). It then does
   `olddoomvect = getvect(doomcom.intnum); setvect(doomcom.intnum, NetISR);`
   ([ipx/DOOMNET.C:50-53](../ipx/DOOMNET.C#L50-L53),
   [sersrc/DOOMNET.C:99-101](../sersrc/DOOMNET.C#L99-L101)) — a classic DOS
   TSR-style interrupt hook. `NetISR` is the function that inspects
   `doomcom.command` and does the actual `SendPacket`/`GetPacket` or
   `WritePacket`/`ReadPacket` transport call.
3. **The driver launches `DOOM.EXE` (or `DOOM2.EXE`) as a child process**
   via `spawnv(P_WAIT, "doom", newargs)`
   ([ipx/DOOMNET.C:63-66](../ipx/DOOMNET.C#L63-L66),
   [sersrc/DOOMNET.C:112-115](../sersrc/DOOMNET.C#L112-L115)) — the driver
   process blocks (`P_WAIT`) for the duration of the game, keeping its
   memory (including the now-hooked interrupt vector and the `doomcom`
   struct) resident while `DOOM.EXE` runs.
4. **The location of the shared `doomcom` struct is passed to `DOOM.EXE` as
   a single flat-address command-line argument appended to argv**, computed
   as `flatadr = (long)_DS*16 + (unsigned)&doomcom` and passed as a decimal
   string after a `-net` flag:
   `newargs[argc] = "-net"; ...sprintf(adrstring, "%lu", flatadr);`
   ([ipx/DOOMNET.C:55-61](../ipx/DOOMNET.C#L55-L61),
   [sersrc/DOOMNET.C:103-109](../sersrc/DOOMNET.C#L103-L109)). This is a
   real-mode "flat" (segment×16 + offset) linear address into the driver's
   own data segment — DOS real-mode processes share one flat 1MB address
   space, so a spawned child can dereference a pointer computed from the
   parent's segment as long as the parent stays resident, which `P_WAIT`
   guarantees. **This is a critically different `-net` argument convention
   than the Linux build's** `-net <consoleplayer> <host> <host>...`
   ([i_net.c:298-321](../linuxdoom-1.10/i_net.c#L298-L321)) — on DOS, `-net`
   takes exactly one argument (an address), with all the actual game-setup
   fields (`numnodes`, `consoleplayer`, `ticdup`, etc.) pre-filled by the
   driver directly into the `doomcom` struct rather than passed as
   additional argv entries.
5. `sersrc/PORT.C` additionally hooks the UART's *hardware* IRQ vector
   (`irqintnum = irq + 8`, [sersrc/PORT.C:193-203](../sersrc/PORT.C#L193-L203))
   for interrupt-driven serial I/O — a second, separate interrupt hook from
   `doomcom.intnum`, used purely for moving bytes on/off the physical COM
   port and unrelated to the DOOM↔driver command interface.

**Cannot be confirmed from this driver-side source alone** (the `DOOM.EXE`
side isn't in this repo): exactly how `DOOM.EXE` would have parsed that
single flat-address argument back into a usable far pointer to `doomcom`,
and exactly what it would have done to invoke `doomcom.intnum` (presumably
an inline `int` instruction via a compiler intrinsic/inline-assembly
wrapper, matching `HSendPacket`/`HGetPacket` → `I_NetCmd`'s role in the
Linux build, but there's no DOS-side equivalent of `i_net.c` here to check
against). Whether `DOOM.EXE` re-validated `doomcom.id == DOOMCOM_ID` the
same way `D_CheckNetGame` does on Linux
([d_net.c:569-570](../linuxdoom-1.10/d_net.c#L569-L570)) is a reasonable
guess given the shared constant, but likewise unconfirmed.

## Mechanism A vs. Mechanism B

| | Mechanism A (linuxdoom-1.10) | Mechanism B (`ipx/`, `sersrc/`) |
|---|---|---|
| Actually used by this repo's buildable binary? | Yes — the only networking code the Makefile links in | No — separate DOS `.EXE`s; not referenced by `linuxdoom-1.10/Makefile` |
| Transport | UDP/IP sockets (`socket`/`sendto`/`recvfrom`) | Novell IPX LAN broadcast/unicast, or raw serial UART (direct cable or modem) |
| Process model | Single process per node; networking code linked directly into the game binary | Two processes per node: a driver (`IPXSETUP`/`SERSETUP`) launches `DOOM.EXE` as a child and stays resident |
| How the "mailbox" struct is shared | `doomcom` is `malloc`'d by the game process itself (`i_net.c:251`); no cross-process sharing needed | `doomcom` lives in the driver's memory; its flat address is handed to the child `DOOM.EXE` process as a `-net <address>` argv string |
| How a send/receive is triggered | Direct C function calls (`I_NetCmd` → `PacketSend`/`PacketGet`) | A DOS software interrupt (`doomcom.intnum`, dynamically chosen in `0x60`-`0x66`) whose vector is hooked to the driver's `NetISR` |
| Payload field in `doomcom_t` | Typed, embedded `doomdata_t data` (checksum/tic-range header + `ticcmd_t[BACKUPTICS]`) | Opaque `char data[512]`; the driver never interprets it as anything but bytes (except the setup-phase `setupdata_t` reuse) |
| `-net` argv convention | `-net <consoleplayer> <host> <host>...` | `-net <flat-address>` (one argument) |
| Shared conceptual contract | Both: a `doomcom_t`-shaped handshake carrying a `datalength`-sized packet of `ticcmd_t`-bearing data per `CMD_SEND`/`CMD_GET`, feeding the same deterministic lockstep simulation model | |
