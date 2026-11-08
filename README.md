# MHI2Q CarPlay Enhanced

CarPlay maps, guidance and phone controls for Audi MHI2Q with an analogue
instrument cluster and a colour MOST map display. Based on
[Luka's mib2q-carplay-rgi](https://github.com/luka-dev/mib2q-carplay-rgi).
Thanks to Luka and the upstream contributors.

![CarPlay map on the analogue instrument cluster](gallery/MOSTAltScreen.jpg)

## Compatibility

The SD package targets **MU1329 / `MHI2Q_ER_AUG22_P5092`**. It was tested on an
Audi A5 B9/F5 with a map-over-MOST cluster (coding 541=1). Use the ZIP for
your exact firmware. Virtual Cockpit (541=2) is untested and requires a
separate firewall change for its cluster map.

## What you get

- **Wired and wireless CarPlay** in the wireless-enabled SD package, with maps
  on the cluster over either connection. The phone-left-in-car reminder still
  works over USB and is skipped on Wi-Fi.
- **MOST cluster maps** with a 10 fps stream target and steering-wheel roller
  zoom. Apple Maps honours separate cluster appearance. Google Maps may use
  the same theme on both screens. Waze ignores zoom and appearance requests.
- **Route guidance** with turn arrows, lane guidance and distance on supported
  cluster and HUD views. Audi guidance stops when the phone takes over navigation.
- **Phone and media** in the cluster, including cover art, calls, recents,
  favourites and battery level. The full contact directory uses Audi’s address book.
- **MMI controls** including touchpad Cursor and D-pad modes, short-press Siri,
  and parking views that keep CarPlay visible.
- Vehicle range, outside temperature and wheel speed sent to the phone,
  plus USB reconnect recovery.

<a id="not-shipped"></a>The package uses stock Audi audio. Spatial audio, 5.1
and stereo upmix are disabled. See [feature support](docs/FEATURES.md).

## Maps on Cluster

Open the CarPlay settings in **MMI Settings → Connection Manager → Audi
Smartphone Interface → CarPlay**.

- **Off** keeps Audi’s map.
- **When navigating** shows CarPlay’s map while the phone owns navigation.
- **Always on** shows CarPlay’s map whenever its stream is available (default).

Guidance arrows work independently. Cluster map appearance has Light, Dark and
Automatic options.

![CarPlay settings on the MMI](gallery/Settings.jpg)

## Download

Choose the MU1329 SD ZIP from [Releases](https://github.com/waterfalldev/mib2q-carplay-enhanced-nonfpk/releases).
For wireless CarPlay, check that the release lists wireless support.
Use the release asset with `mod/` at the ZIP root.

## Install on the car

This modifies firmware files and configuration. The installer checks the unit
and keeps verified backups. Remove other CarPlay cluster or AltScreen mods
with their own uninstallers first.

1. Extract the SD ZIP to the M.I.B. card root so `mod/` is directly on the card.
2. Disconnect CarPlay and run **M.I.B. → Advanced Settings → Run Custom Script**.
   On older M.I.B. versions, use **Run individual script**.
3. Wait for **Installation complete.** Then restart the head unit manually
   with CarPlay disconnected.

To uninstall, run the same entry with the same card. It saves logs and restores
the original files. Wait for **Uninstall complete.** before restarting. Roll
back before a firmware update. See the [installation and recovery guide](docs/build-and-deploy/DEPLOY_AND_RELEASE.md).

## Build from source

Follow the [build guide](docs/build-and-deploy/BUILD_SYSTEM.md). You’ll need
verified stock firmware inputs.
