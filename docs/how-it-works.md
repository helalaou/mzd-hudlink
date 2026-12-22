# How HUDLink works

This page follows a CarPlay instruction from the iPhone to the head-up display,
then describes the checks the installer makes before it changes anything on the
head unit. The source files mentioned here contain the same details in their
comments, next to the code.

## Why CarPlay directions never reach the HUD

On Mazda Connect CMU150 firmware 74.00.324, the HUD displays whatever the head
unit's navigation service, `com.jci.vbs.navi`, sends it, and only the built-in
navigation ever sends it anything. The head unit's CarPlay process,
`jciCARPLAY`, shows CarPlay on the center screen and keeps track of who is
giving directions. But it never asks the iPhone for route guidance, and it has
no code to turn CarPlay's maneuvers into HUD frames. HUDLink adds both, running
inside that same process.

## The data path

![HUDLink data path: iPhone, iAP2 transport, device manager, jciCARPLAY with HUDLink, com.jci.vbs.navi, Active Driving Display](images/hudlink-architecture.png)

In more detail, with the source file that handles each step:

```
iPhone, navigating in Apple Maps or Google Maps
  |  iAP2 route guidance updates, over a cable or a wireless adapter
  v
device manager (ipoddev) -> System V message queue
  |
  v
jciCARPLAY  <- libpatch-blmjcicarplay.so, preloaded with LD_PRELOAD
  |  devmgr_shim.cpp   msgrcv() hook: sees every message the process receives
  |  nav.cpp           decodes maneuvers and guidance, picks the one to show
  |  hud/hud_send.cpp  builds the HUD frame and sends it from its own thread
  v
com.jci.vbs.navi, through the head unit's libjcidbus and libjcivbsnaviclient
  |  SetHUDDisplayMsgReq   turn icon and distance
  |  SetHUD_Display_Msg2   road name
  v
Active Driving Display
```

Two settings make this work, and the installer writes both:

- `LD_PRELOAD` in the `jciCARPLAY` entry of `/jci/sm/sm.conf` and
  `/jci/sm/sm_WCP.conf` loads the bridge into the CarPlay process. The head
  unit uses one file or the other depending on its board type, so both get the
  entry.
- `NaviSupported` set to `TRUE` in `/etc/devmgr_config_master.xml` makes the
  device manager tell the iPhone that the car accepts route guidance.

## Process check: main.cpp

Because of `LD_PRELOAD`, the bridge's constructor runs in every process that
inherits the variable. It checks `/proc/self/cmdline` and only becomes active
in the CarPlay process, which the system manager starts as
`sm_svclauncher -l jciCARPLAY /jci/carplay/blmjcicarplay.so 0 -a`. In every
other process, the hooks pass each call through unchanged.

The constructor also installs the fatal-signal handlers behind the off switch
(see below).

## Asking for route guidance: devmgr_shim.cpp

`jciCARPLAY` talks to the iPhone through the device manager's client library,
`libdevmgr_interface.so`. Once a CarPlay session is up, it calls
`eDevMgriPodStartCallStateUpdates`, `eDevMgriPodStartCommunicationUpdates` and
`eDevMgriPodSendLocationInformation`. The bridge wraps all three: it passes
each call on unchanged, then arms navigation. Arming does three things:

1. It starts the HUD sender, which connects to the service bus on its own
   thread. Early in a cold boot the bus may not be up yet, so the sender keeps
   trying for 5 minutes, waiting a little longer each time.
2. It calls `eDevMgriPodStartNaviRouteGuidenceUpdates` to ask the iPhone for
   route guidance, a call `jciCARPLAY` never makes on its own. A background
   thread repeats the request every 5 seconds for as long as the process runs.
3. That thread also subscribes to two CarPlay status signals through the head
   unit's own `libjcicarplay_client.so`: `TurnByTurnEntitySignal`, which says
   who is giving directions (0 nobody, 1 CarPlay, 2 the built-in navigation),
   and `SessionDeactiveSignal`, which fires when the session ends. The HUD is
   cleared when CarPlay stops giving directions and when the session ends. If
   the subscription fails, it's tried again with each request for 5 minutes.

## Reading route guidance: the msgrcv() hook

The device manager's receive thread runs inside `jciCARPLAY` and pulls each
iAP2 event off a System V message queue with `msgrcv()`. The bridge's version
of `msgrcv()` calls the real function first. Once navigation is armed, it
passes the two message types it cares about on to `nav.cpp`. It never modifies
a message, so CarPlay receives exactly what it would without the bridge.

## Decoding: nav.cpp

The device manager converts the iPhone's updates into two fixed-layout
messages. The offsets below come from disassembling the device manager on
firmware 74.00.324.

**Maneuver, type `0x8059`, 840 bytes:** one message per maneuver on the current
route.

| Offset | Type | Field |
|---|---|---|
| `0x1c` | u32 | validInfo: which optional fields are present (`0x10` road name, `0x800` roundabout junction) |
| `0x20` | u32 | index, in the upper 16 bits |
| `0x24` | char[256] | maneuverDesc, the instruction text |
| `0x124` | u32 | length of maneuverDesc |
| `0x128` | u32 | maneuverType |
| `0x12c` | char[256] | afterManeuverRoadName, the road the maneuver leads onto |
| `0x33c` | u32 | driveSide: 0 right-hand traffic, 1 left-hand traffic |
| `0x340` | u32 | junctionType: 0 intersection, 1 roundabout |
| `0x346` | s16 | junctionElementExitAngle: the bearing of the exit taken; 0 is straight on, negative is left, positive is right |

**Guidance, type `0x8058`, 1628 bytes:** the route status.

| Offset | Type | Field |
|---|---|---|
| `0x34c` | u32 | distance to the next maneuver, in meters |
| `0x458` | u16 | maneuverList[0], the index of the next maneuver |
| `0x656` | u16 | number of entries in maneuverList |

### Picking the maneuver to show

A route's maneuvers come as a list that starts at index 0. The iPhone sends the
list a few maneuvers at a time as the car goes along, and sends a new list from
index 0 whenever it recalculates the route. That means an index is just a
position in the latest list, not a stable ID, and a maneuver sent again with
the same index replaces the earlier copy.

The bridge buffers the maneuvers in the current list. Some entries only
describe the road you're already on and are never shown: types 0 NoTurn,
5 FollowRoad, 11 StartRoute and 18 StartRouteWithUTurn. Index 0 is always one
of these.

Each guidance message names the next maneuver, the head, in maneuverList[0].
The HUD shows the head's maneuver, or, when the head is one of the entries
that are never shown, the first maneuver after it that is shown. Every entry
from the head up to that maneuver has to be buffered. If one is missing, for
example because the HUD was cleared while the iPhone carried on with the list,
the HUD keeps showing what it already has rather than skip to a later turn.
It shows the maneuver, with the head's distance, as soon as the way to it is
known. A new
list doesn't use the old list's head; the HUD waits for the new list's own
guidance, unless that guidance came just before the list, as it can at the
start of a route. Within a list the head only moves forward, so a lower head
after a maneuver was shown means a new list is coming, and the old list's
maneuvers are dropped.

The road name comes from the selected maneuver. Apple leaves it empty for many
turns, and in that case the instruction text is shown instead.

### From maneuver type to HUD icon

`maneuverType` uses the same values as Apple's `CPManeuverType`. The HUD
sender, on the other hand, expects Android Auto's turn events (the values
headunit uses), so `classify()` translates between the two:

| maneuverType | HUD |
|---|---|
| 1 Left, 20 LeftTurnAtEnd; 2 Right, 21 RightTurnAtEnd | turn left; turn right |
| 47 SharpLeft; 48 SharpRight | sharp turn |
| 49 SlightLeft; 50 SlightRight | slight turn |
| 13 KeepLeft; 14 KeepRight; 51-53 ChangeHighway | fork |
| 4 UTurn, 26 UTurnWhenPossible | U-turn, on the side the traffic drives on |
| 8 OffRamp, 22 and 23 HighwayOffRamp; 9 OnRamp | off ramp; on ramp |
| 6, 7, 19, 28-46 RoundaboutExit1..19, or junctionType 1 | roundabout, one of 12 icons chosen from the exit angle |
| 15-17 Ferry | ferry |
| 10, 12, 27 Arrive; 24 ArriveLeft; 25 ArriveRight | destination |
| 3 Straight, the skipped types, anything else | straight on |

### Distance

The guidance message gives the distance in meters. The metric build shows
meters under 1 km and kilometers beyond that. The imperial build
(`UNITS=imperial`) shows feet, rounded to the nearest 10, under 0.1 mile, and
miles to one decimal place beyond that.

## Sending to the HUD: hud/hud_send.cpp

The sender is adapted from [headunit](https://github.com/Trevelopment/headunit)'s
HUD code. Rather than using a D-Bus binding of its own, it goes through the head
unit's own libraries, `libjcidbus` and `libjcivbsnaviclient` (declared in
`oem/`), and makes the same calls the built-in navigation makes. Two things
follow from this: `libjcidbus` keeps the process alive if the service bus
disappears (for example when switching between CarPlay and Android Auto), and
it runs its own I/O thread.

The decoder runs on the device manager's receive thread, which must never
block, so it only writes a snapshot under a sequence lock and wakes the sender
thread. The sender compares the snapshot with what it last sent and makes the
calls: `SetHUDDisplayMsgReq` for the icon and the distance,
`SetHUD_Display_Msg2` for the road name.

A new maneuver waits up to 2 seconds for its distance. At the start of a route,
CarPlay can send the first maneuver before the first valid distance, and
drawing it then would show "0 m". Apple Maps sends the distance within a second.
Google Maps can send none while the next maneuver is the start of the route, so
after 2 seconds the sender draws the maneuver anyway, with 0 ft or 0 m until a
distance comes.
When the HUD is cleared at the end of a route, the last distance is forgotten
as well, so the next route's first maneuver also waits for its own distance.

A ticker wakes the sender twice a second to resend the current frame, as the
built-in navigation does, so the HUD doesn't time it out. The sender also
clears the HUD at startup, because the HUD keeps its last frame across a
restart, and whenever directions end.

Directions can end in several ways, and the sender clears the HUD for each:

- CarPlay stops giving directions or the session ends (the two status signals
  above).
- The guidance has listed no maneuver for 3 seconds: the route is over, or an
  app that gives no directions, such as Waze, took over the turn-by-turn
  session.
- No guidance has come for 2 minutes. The iPhone can go quiet for a minute
  while the car waits, so the route is kept and shown again when guidance
  resumes, unless the HUD was showing the destination: after arriving, the
  iPhone simply stops.

If a clear fails, for example while the service bus is down, the sender tries
again on every tick and sends nothing else until the clear gets through. After
a clear it also ignores what the decoder passes on until the decoder has
forgotten the cleared route, so a message that was being decoded during the
clear can't bring the old maneuver back.

The HUD's font can draw ASCII and two-byte UTF-8 characters, but it drops
three-byte ones. With `VIETNAMESE=1`, Vietnamese letters with two diacritics
are replaced with the closest letter the font has. Otherwise, road names are
sent as they are.

## Logs, the diagnostic build and the off switch

- **Release build:** logs errors only, to `/tmp/carplay_bridge.log`, capped at
  256 KB. `/tmp` lives in RAM, so the log starts fresh whenever the head unit
  restarts.
- **Diagnostic build** (`make diag`): logs at debug level to
  `/data_persist/cp-hud-mod/diag.log`. Each start of CarPlay gets a new file,
  and the two before it are kept as `diag.1.log` and `diag.2.log`. Each file is
  capped at 384 KB and begins with the process's command line and library
  settings. Guidance request retries are logged at first, then only when the
  result changes, plus about once every five minutes. The Save logs step copies
  these files to the USB drive.
- **Off switch:** if the CarPlay process dies from a fatal signal (`SIGSEGV`,
  `SIGBUS`, `SIGABRT`, `SIGFPE` or `SIGILL`) while the bridge is active, the
  handler writes the signal, the registers, a backtrace and the memory map to
  `/data_persist/cp-hud-mod/off-after-crash.txt`, using only async-signal-safe
  calls. It then lets the process die exactly as it would have anyway. As long
  as that file exists, the bridge stays inactive on every start, so a fault
  can't repeat on every drive. Running Install again copies the file to the USB
  drive and deletes it, which turns the bridge back on.
- **Save logs** (`usb/hudlink-logs.sh`): copies the logs above, the CarPlay
  service entry and process environment, and the device manager settings to
  `logs/check-<date>-<time>/` on the drive. It also saves a backup of
  `sm.conf`, `sm_WCP.conf` and `devmgr_config_master.xml` in `backup/`, checks
  each copy against the original's md5 and records the sums in `md5.txt`. It
  only reads from the head unit.

## The installer: usb/hudlink.sh

The installer is a POSIX shell script written for the head unit's BusyBox. It
ships no Mazda files. Instead, it edits the files already on the head unit, and
only when they're in a state it recognizes.

**States.** Each `sm` config file is classed as `orig` (the factory
`jciCARPLAY` entry), `new` (exactly the entry HUDLink writes) or `other`. An
entry only counts as `orig` or `new` if applying or undoing the edit gives back
the file byte for byte, and if it has the expected number of `environ_var`
lines. Files with CR line endings or with two `jciCARPLAY` entries count as
`other`, and the installer won't touch them. `NaviSupported` must appear
exactly once, set to `TRUE` or `FALSE`.

**Checks before any change.** The installer verifies:

- its own md5, the md5 of the file list and the md5 of every file it brings;
- the firmware version, 74.00.324;
- that the running CarPlay service has the factory library path;
- the free space on `/data_persist`, `/jci` and `/etc`.

**Testing the bridge on the head unit.** The new bridge is copied next to the
installed one under a temporary name, then tested with the CarPlay service's
library path before anything points to it:

1. The dynamic loader traces its libraries with `LD_BIND_NOW` and `LD_WARN`
   set, which catches a missing library or symbol version.
2. CarPlay's library list is traced with and without the bridge preloaded.
   Apart from the bridge itself, the two lists must match.
3. The bridge is preloaded into `/bin/true`, a throwaway program, which must
   run and print nothing.

If any test fails, nothing on the head unit has changed.

**Writing files.** Each file is written to a temporary copy that keeps the
original's owner and permissions. The copy is checked against the expected md5
and then renamed over the original in a single step, so a file is always
either the old version or the new one, never something in between.
`NaviSupported` is only changed if that one value is the only difference and
changing it back gives the current file. If a write fails during Install, the
factory state is restored in a safe order: the service entries first, then
`NaviSupported`, and finally the bridge's folder, once nothing points to it
anymore.

**Uninstall** runs the same process in reverse. If `NaviSupported` was already
on before HUDLink was installed (the installer records this in
`navi-was-on.txt`), it stays on.

**Exit codes.** `launcher.sh` reads the installer's exit code to decide whether
to offer a reboot: 0 means nothing changed, 1 means it failed and nothing
changed, and 2 means something changed.

`tests/run.sh` tests each of these cases on a fake head unit.
