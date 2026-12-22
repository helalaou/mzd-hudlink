# Mazda HUDLink

**View Your CarPlay directions, on your Mazda's head-up display.** HUDLink bridges
Apple CarPlay, wired or wireless, to the factory head-up display of
first-generation Mazda Connect cars. Apple Maps and Google Maps directions
appear on the HUD the same way the built-in SD-card navigation's directions do,
and the HUD's speed and traffic sign display keeps working.

![Left turn onto Shady Ave: the HUD shows the same left arrow, 0.3 mi and road name as the CarPlay screen](docs/images/hudlink-left-turn.jpg)

![Right turn onto Tilbury Ave: the HUD shows the same right arrow, 50 ft and road name as the CarPlay screen, next to the 25 mph speed limit](docs/images/hudlink-right-turn.jpg)

Two turns in the author's car. The HUD (amber) shows the same turn, distance
and road name as CarPlay (green), and in the second photo the speed limit stays
on the HUD next to the directions.

## Why

Mazda only began showing CarPlay directions on the HUD around the 2023–2024
model years. On earlier cars with the first-generation Mazda Connect head unit
(CMU150), the HUD only shows directions from the built-in SD-card navigation.
That is true whether CarPlay came from the factory, from Mazda's official
upgrade (typically around $600 at a dealer) or from an aftermarket adapter, and
no firmware update or dealer part changes it. HUDLink adds the missing link
inside the head unit. [Background](docs/background.md) has the details, the
models that came with CarPlay, and sources.

## Features

- **Live turn-by-turn directions.** The distance counts down as you drive, the
  HUD follows route recalculations, and it clears when the route ends or
  CarPlay disconnects.
- **Turn icons** for turns, forks, highway changes, ramps, U-turns, roundabouts
  with the exit to take, ferries and the destination.
- **Road names** for the road you're turning onto.
- **Works with the navigation SD card.** The speed limit and road signs from the
  card stay on the HUD next to CarPlay's directions. They don't come from
  CarPlay: HUDLink only takes the turn, distance and road name from the iPhone.
- **Wired or wireless CarPlay.** The bridge runs inside the head unit's own
  CarPlay process, so the connection type doesn't matter.
- **Nothing on the phone.** No app to install and no internet connection
  needed.
- **Off switch.** If CarPlay crashes while the bridge is running, the bridge
  turns itself off until it is installed again. CarPlay keeps working.

## What works

| | Status |
|---|---|
| Apple Maps | Works: arrow, distance and road name |
| Google Maps | Works: arrow, distance and road name |
| Waze | Doesn't work: it sends no turns to the head unit ([why](#known-issues)) |
| Wireless CarPlay | Works through a hub with smartBox firmware |
| Wired CarPlay | Works |
| Navigation SD card inserted | Works: the card's speed limit and road signs stay on the HUD |
| Colour windshield HUD and monochrome flip-up HUD | Both work |
| Feet and miles, or meters and kilometers | Both, chosen when you build |

[Tested](#tested) lists the cars behind this table.

## Requirements

- A Mazda with the first-generation Mazda Connect head unit (CMU150) on
  firmware 74.00.324, and a head-up display. In North America that's the
  2014–2018 Mazda3, 2016–2021 Mazda6 and CX-3, 2016–2020 CX-5 and CX-9, and
  2016–2023 MX-5 Miata ([Background](docs/background.md#which-mazdas-have-the-cmu150)
  has the details). The second-generation Mazda Connect is not supported.
- An iPhone with CarPlay, connected by cable or through a wireless adapter with
  smartBox firmware (see [Known issues](#known-issues)).
- A computer with git and Docker (Docker Engine on Linux, or
  [Colima](https://github.com/abiosoft/colima) or Docker Desktop on macOS).
- A USB drive formatted as FAT32, 32 GB or smaller.

## Quick start

1. **Build the USB files:**

   ```bash
   tools/make-usb.sh --units imperial
   ```

   Use `--units metric` for meters and kilometers. The files go to `dist/usb/`.
2. **Set up the drive.** Unzip `mzd-v74-tweaks-1.0.1.zip` from the
   [mzd-v74-tweaks releases](https://github.com/piotrmocko/mzd-v74-tweaks/releases)
   to the root of the drive, then copy everything from `dist/usb/` over it. On
   a Mac, delete the hidden `._` files afterwards:

   ```bash
   find /Volumes/MYDRIVE -name '._*' -delete
   ```

   Use 1.0.1 even though newer releases exist: HUDLink hasn't been tested with
   the 2.0.0 files yet.

3. **Back up.** In the car, plug in the drive, press **Skip** at STEP 1, then
   **Open** and **Save** at STEP 2. Copy the `backup/` folder from the drive's
   `logs/check-<date>-<time>/` folder to your computer.
4. **Install.** Plug the drive in again, press **Open** and **Install** at
   STEP 1, **Skip** at STEP 2, then **Reboot now**. Pull out the drive while
   the screen is black.
5. **Drive.** Start a route in Apple Maps or Google Maps.

Install only edits the CarPlay service entry and one device manager setting,
and adds the bridge. It tests the bridge on the head unit before changing
anything, and Uninstall puts every file back byte for byte. The
[install guide](docs/install.md) covers each step in detail, plus uninstalling,
updating, every message the installer can show, and troubleshooting.

## How it works

![HUDLink data path: iPhone, iAP2 transport, device manager, jciCARPLAY with HUDLink, com.jci.vbs.navi, Active Driving Display](docs/images/hudlink-architecture.png)

The iPhone already sends route guidance to the car. HUDLink runs inside the
head unit's CarPlay process, asks the iPhone for that guidance, decodes each
maneuver, and passes it to the factory HUD service through the same calls the
built-in navigation makes. [How HUDLink works](docs/how-it-works.md) covers the
message formats and the installer's checks.

## Tested

| Car | Head unit | HUD | CarPlay | Navigation SD card | Working apps |
|---|---|---|---|---|---|
| The author's Mazda CX-5 | CMU150, firmware 74.00.324A, North America | Colour windshield HUD | Wireless, through a third-party hub with smartBox firmware (Carabc "smartbox bfcf") | Inserted | Apple Maps, Google Maps |
| 2017 Mazda3 Grand Touring hatchback (BN), [reported by a user](https://github.com/helalaou/mzd-hudlink/issues/2) | CMU150, firmware 74.00.324A, North America | Monochrome flip-up HUD | Wired, through an aftermarket USB hub | Removed | Apple Maps, Google Maps |

In the author's CX-5, with the navigation SD card inserted, the HUD shows turn
arrows, distance to the turn and road names, and the speed limit and road signs
keep showing next to them. Apple Maps and Google Maps were last checked there on
December 22, 2026, with the current code, on a 20-minute drive. Longer drives
with this version haven't been tested yet. The Mazda3 report
confirms the guidance and the distance countdown on the flip-up HUD; its longer
checks (navigation SD card, route recalculation, repeated power cycles) are
still pending.

The original bridge was developed on the Asian (ADR) version of firmware
74.00.324. The author's car also runs other tweaks from mzd-v74-tweaks and its
own theme changes, which aren't part of HUDLink.

## Known issues

- **Waze doesn't work.** Logs from the author's CX-5 show Waze taking over
  CarPlay's turn-by-turn session without listing a single turn, so there is
  nothing for HUDLink to draw. Apple Maps and Google Maps send their turns over
  the same connection. A
  [Mazda6 owner's logs](https://github.com/KidMixer/mazda-carplay-hud/issues/10)
  show the same. It would need a change in what Waze sends. If Waze takes over
  during a route, HUDLink clears the last turn instead of leaving it on the HUD.
- **Some wireless adapters block route guidance.** A Carlinkit CPC200-U2W
  leaves the HUD blank; adapters with smartBox firmware work
  ([mazda-carplay-hud#2](https://github.com/KidMixer/mazda-carplay-hud/issues/2)).
- **Only firmware 74.00.324 is supported.** The installer refuses anything else.

## Bugs fixed since the fork

HUDLink fixes all of these bridge bugs. Each fix has a test that runs on the
build machine, and the [changelog](CHANGELOG.md) has the details.

**Missing or stuck turns**

- Fixed the HUD freezing partway through long routes, once 48 maneuvers had
  arrived.
- Fixed the HUD getting stuck when the iPhone sent a maneuver again.
- Fixed the missing first turn on routes that start with "follow the road"
  entries.
- Fixed the HUD staying dead for the whole drive after a cold boot.

**Wrong turns or distances**

- Fixed "0 m" flashing at the start of a route. If an app sends no distance, as
  Google Maps can at the start of a route, the arrow still appears after 2
  seconds.
- Fixed turns being drawn with the previous turn's distance.
- Fixed distances over 100 km being dropped.
- Fixed a later turn being shown as the next one while maneuvers were missing.
- Fixed old turns flashing after a recalculation or at the start of a new route.

**A HUD that didn't clear**

- Fixed the last turn staying on the HUD after arriving, or when Waze took over.
- Fixed failed clears never being tried again, for example while switching to
  Android Auto.

## Documentation

- [Install guide](docs/install.md): each step in detail, uninstalling,
  updating, the installer's messages, troubleshooting and the off switch.
- [Background](docs/background.md): which Mazdas have CarPlay, why their HUD
  doesn't show its directions, and sources.
- [How HUDLink works](docs/how-it-works.md): the data path, the message
  formats and the installer's checks.
- [Building](docs/building.md): build options, tests and the repository
  layout.
- [Changelog](CHANGELOG.md): everything changed since the fork.

## About this fork

HUDLink is a fork of
[mazda-carplay-hud](https://github.com/KidMixer/mazda-carplay-hud) (AGPL-3.0)
at commit `9782e92`. Since the fork:

- Got it working over wireless CarPlay, using a diagnostic build to find out
  why the HUD stayed blank.
- Rewrote the installer from scratch: it tests the bridge on the head unit
  first, edits only what it needs to, and restores every file on uninstall.
- Cleaned up the bridge's code and added feet and miles, the off switch, Save
  logs with a backup, and leaner logging.
- Fixed the bridge bugs [listed above](#bugs-fixed-since-the-fork).
- Added reproducible builds, a USB packaging script and tests that run on a
  fake head unit.

## Credits

- **KID MIXER-MODER**,
  [mazda-carplay-hud](https://github.com/KidMixer/mazda-carplay-hud)
  (AGPL-3.0): the original CarPlay-to-HUD bridge HUDLink is forked from.
- **Trevelopment and the headunit contributors**,
  [headunit](https://github.com/Trevelopment/headunit) (AGPL-3.0): the HUD
  sender is adapted from its HUD code.
- **lmagder**, [m3-toolchain](https://github.com/lmagder/m3-toolchain): the ARM
  cross-compiler used for builds. The build container downloads it.
- **piotrmocko**, [mzd-v74-tweaks](https://github.com/piotrmocko/mzd-v74-tweaks)
  (CC BY-NC-SA 4.0): its release provides the file that starts HUDLink from the
  USB drive. None of its files are included here.
- Findings from the original project's issues by ibm0078 and AmbrosiaAS
  (wireless adapters, [#2](https://github.com/KidMixer/mazda-carplay-hud/issues/2)),
  SlendyMilky (Waze, [#10](https://github.com/KidMixer/mazda-carplay-hud/issues/10))
  and ScorpAL (a review of the original installer,
  [#6](https://github.com/KidMixer/mazda-carplay-hud/issues/6)), and by Cyphnx
  in the
  [v2.0.0-imperial release notes](https://github.com/KidMixer/mazda-carplay-hud/releases/tag/v2.0.0-imperial)
  (the "0 m" frame at the start of a route).

Full attribution is in [NOTICE.md](NOTICE.md) and [AUTHORS](AUTHORS).

## License

GNU Affero General Public License v3.0 or later ([LICENSE](LICENSE)). The
bridge comes from mazda-carplay-hud and the HUD sender from headunit, both
AGPL-3.0, so HUDLink has to stay under the same license. Anyone who shares
HUDLink, modified or not, has to provide the source code under that license.

## Disclaimer

HUDLink is an unofficial modification. It isn't affiliated with, endorsed by or
supported by Mazda Motor Corporation, Apple Inc. or Google LLC. Mazda, Mazda
Connect, CarPlay, Apple Maps and Google Maps are trademarks of their respective
owners. Modifying your head unit's software is at your own risk and may affect
your warranty, and HUDLink comes with no warranty of any kind.
