# Feature support

## Supported configuration

The SD package targets MU1329 / `MHI2Q_ER_AUG22_P5092`, with an analogue
instrument cluster and colour map-over-MOST display (coding 541=1).
Virtual Cockpit requires additional firewall configuration and has not been validated.

## Included

- Wired and wireless CarPlay in the wireless SD package. The phone-left-in-car
  reminder is skipped on Wi-Fi and remains active over USB.
- CarPlay maps on the cluster: Off, When navigating or Always on.
- Guidance arrows, lane guidance, distance and navigation text.
- A 10 fps target for the MOST map, steering-wheel zoom and Light / Dark /
  Automatic appearance. Apple Maps honours separate cluster appearance.
  Google Maps may share the MMI theme. Waze ignores zoom and appearance requests.
- Cover art, calls, recents, favourites and phone battery on the cluster.
- Directory contacts through Audi's address-book service, refreshed on reconnect.
- Vehicle range, outside temperature and wheel speed sent to the phone.
- Short-press Siri and automatic dismissal of the CarPlay telephone popup.
- MMI touchpad Cursor and D-pad modes. Cursor mode supports knob clicks and two-finger gestures.
- USB reconnect recovery, smaller video-decoder queues and reduced media scanning.

Maps on Cluster and guidance arrows are independent settings. The standard Audi
stereo path remains in use.

## Not enabled

| Feature | Limitation |
| --- | --- |
| Spatial audio, stereo UpMix and 5.1 | Audio processing is disabled; multichannel output on the internal amplifier needs separate routing/DSP support. |
| Enhanced Siri | Short-press activation is supported; enhanced voice mode is not enabled. |
| CarPlay video playback and partial-360 display | Not enabled by the parking-popup behavior. |

Disabled components may remain in the source tree. See the
[architecture](reference/ARCHITECTURE.md) and [build profile](build-and-deploy/BUILD_SYSTEM.md#build-profile-and-validation)
for implementation details.
