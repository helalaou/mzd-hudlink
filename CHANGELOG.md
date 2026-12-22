# Changelog

## 1.0.0 (unreleased)

The first HUDLink release, forked from
[mazda-carplay-hud](https://github.com/KidMixer/mazda-carplay-hud) at commit
`9782e92` and tested in a car over wireless CarPlay with Apple Maps and Google
Maps, with the navigation SD card inserted.

### Added

- **USB installer** (`usb/hudlink.sh`) with on-screen Install and Uninstall
  buttons. It only edits the `jciCARPLAY` service entry, tests the bridge on the
  head unit before anything points to it, writes through checked temporary
  copies, restores the factory files if a write fails, and on uninstall removes
  exactly what it added.
- **USB launcher** (`usb/launcher.sh`) and a **Save logs** step
  (`usb/hudlink-logs.sh`) that copies everything a bug report needs to the
  drive, along with a checked backup of the three files Install changes.
- **Feet and miles** on the HUD (`UNITS=imperial`).
- **Off switch:** if the CarPlay process crashes, the bridge stays off until
  Install is run again.
- **Diagnostic build** (`make diag`) that keeps a detailed log on the head unit.
- **Tooling:** a pinned build container (`tools/build.sh`), a script that
  assembles the USB files (`tools/make-usb.sh`), and tests (`tools/test.sh`)
  that run the USB scripts on a fake head unit and the bridge's decoder and HUD
  sender against fake head unit libraries.

### Changed

- The CarPlay service keeps its factory `LD_LIBRARY_PATH`.
- All log lines go to one size-capped log file, and guidance request retries
  are only logged when the result changes.
- The HUD sender builds and sends each frame in a single path and clears the
  HUD with one request.
- Builds are reproducible: the bridge sources are linked in a fixed order, and
  objects are rebuilt whenever the build options change.
- The toolchain path is set on the `make` command line instead of through a git
  submodule.
- Every bridge source file was cleaned up, and the comments were rewritten to
  match the code.

### Fixed

- The HUD no longer freezes partway through a long route. The iPhone sends a
  route's maneuvers a few at a time, and once 48 had arrived, the rest were
  dropped.
- A route that starts with "follow the road" entries shows its first turn, and
  a maneuver that the guidance names before it arrives is shown, with its
  distance, as soon as it does.
- A maneuver the iPhone sends again replaces the earlier copy. It used to empty
  the list, which left the HUD stuck until the route was recalculated.
- The HUD no longer keeps the last maneuver for good when the iPhone stops
  giving directions without CarPlay saying so: after arriving, when an app that
  gives no directions, such as Waze, takes over, or when guidance stops coming.
  It is cleared once the guidance has listed no maneuver for 3 seconds, or no
  guidance has come for 2 minutes; after a quiet spell mid-route, the route
  comes back with the next guidance.
- A HUD clear that fails, for example while the service bus is down during a
  switch to Android Auto, is tried again until it gets through, and the last
  maneuver is not sent again meanwhile. Before, the failed clear was dropped
  and the keep-alive kept the maneuver on the HUD for the rest of the drive,
  over the Android Auto HUD mod's frames too.
- A maneuver more than 100 km away shows its own distance. Such distances were
  dropped, so after a turn followed by a long highway drive the HUD showed the
  previous turn's distance, and a route whose first maneuver was that far away
  showed nothing at all until it came within 100 km.
- After a cold boot, the HUD no longer stays dead because the service bus was
  not up yet: the sender keeps trying to connect for 5 minutes, and the
  subscription to CarPlay's status signals is tried again too. One failed
  attempt used to last until the head unit slept and woke. The subscription
  now also runs on the bridge's own thread, so arming never waits for the HMI
  bus on the CarPlay process's thread. A clear asked for while the sender was
  still connecting no longer wipes a route that started meanwhile.
- A route started soon after the last one ended no longer shows the old
  route's turns when its guidance comes before its maneuvers.
- If maneuvers between the car and the next one the bridge knows are missing,
  for example after the HUD was cleared while the iPhone carried on with the
  route, the HUD waits for them instead of showing a later turn as the next
  one.
- A maneuver whose distance has not come yet is no longer drawn with the
  previous maneuver's distance: it waits for its own, for up to 2 seconds.
- After a recalculation, the HUD no longer flashes the new route's maneuver
  that has the old route's position in the list.
- The HUD no longer shows "0 m", or the previous route's last distance, at the
  start of a route: a maneuver waits up to 2 seconds for its distance. An app
  that sends no distance, as Google Maps did in the car while the next
  maneuver was the start of the route, still gets its arrows, with 0 ft or 0 m
  until a distance comes.
  Cyphnx described the "0 m" frame in the
  [v2.0.0-imperial release notes](https://github.com/KidMixer/mazda-carplay-hud/releases/tag/v2.0.0-imperial)
  of mazda-carplay-hud.

### Removed

- The original install scripts (`install/`), replaced by `usb/`.
- The compiled-out speed limit code, the reverse-engineering switches and an
  unused copy of headunit's D-Bus proxies.
