<h1 align="center">RadarMASH</h1>

<p align="center">
  <b>Open firmware for the GeekMagic Radar 360.</b><br>
  A real radar sweep, the aircraft over your house, and where they are going.
</p>

<p align="center">
  <a href="https://github.com/jamielovelock/RadarMASH/actions/workflows/ci.yml"><img src="https://github.com/jamielovelock/RadarMASH/actions/workflows/ci.yml/badge.svg" alt="Build status"></a>
  <a href="https://github.com/jamielovelock/RadarMASH/releases/latest"><img src="https://img.shields.io/badge/download-latest%20firmware-2ea44f" alt="Download the latest firmware"></a>
  <img src="https://img.shields.io/badge/licence-GPL--3.0--or--later-blue" alt="Licence: GPL-3.0-or-later">
</p>

<p align="center">
  <img src="docs/img/sweep.gif" width="388" alt="The radar screen: a green sweep turning over a dark map, with aircraft, trails and a tag box showing a flight's route">
</p>

<p align="center"><sub>Straight from the simulator, which draws exactly what the device draws. Demo traffic; map © OpenStreetMap contributors.</sub></p>

The Radar 360 is a 2.1-inch round desk display that shows aircraft near you. RadarMASH replaces its firmware with one
you can read, change and trust: it tells you which flight is overhead, who operates it and where it is really going, over
a map of your own area, on a sweep that behaves like the real thing.

Named for Radar O'Reilly, who always heard the choppers first.

<p align="center">
  <a href="https://github.com/jamielovelock/RadarMASH/releases/latest/download/radarmash-radar21en.bin"><b>⬇ Download the latest firmware</b></a>
  &nbsp;·&nbsp; <a href="#install">How to install</a>
  &nbsp;·&nbsp; <a href="#try-it-without-a-radar">Try it without a radar</a>
</p>

---

## What it looks like

<table>
  <tr>
    <td align="center"><img src="docs/img/radar-map.png" width="330" alt="Radar over a dark map with one flight highlighted"><br><sub>A highlighted flight, with its route</sub></td>
    <td align="center"><img src="docs/img/radar-sky.png" width="260" alt="Radar showing several aircraft with trails"><br><sub>Trails follow each aircraft's real path</sub></td>
    <td align="center"><img src="docs/img/radar-green.png" width="260" alt="Radar with a green-tinted map"><br><sub>Green map style</sub></td>
  </tr>
  <tr>
    <td align="center" colspan="3"><img src="docs/img/radar-alert.png" width="330" alt="Radar with a red flashing notice: 7700 KLG5, 17 km away, press to look; the aircraft is drawn in red"><br><sub>An emergency squawk (demo traffic), and the clock</sub></td>
  </tr>
</table>

## What it does

**A proper radar scope**
- A rotating sweep with a fading trail, at a speed you choose.
- Aircraft flash bright as the sweep passes and fade until it comes round again, like a real display.
- Range rings, and five ranges from 10 to 160 km on the button.
- The time of day, with the time zone worked out from where the radar is (or set by hand).
- Around 30 to 40 frames a second on the device.

**The aircraft, properly identified**
- Live positions from free community feeds, gliding smoothly between updates.
- Different shapes for light aircraft, single-aisle and twin-aisle airliners, helicopters and military aircraft.
- A tag box that steps through the aircraft in view: callsign, route, type, level and speed, your choice of which.
- Heights and speeds as aircraft give them (flight levels and knots) or, with a switch, in metres and km/h. Distances in
  km, or in miles if you choose °F and mph.
- Aircraft types as codes or in words: A388 or A380-800, one switch (about 190 common types; the rest keep their code).
- Airline name, origin and destination, **checked for sense**. Route databases are often wrong, because flight numbers
  get reused. RadarMASH tests each route against where the aircraft is, which way it is heading and whether it is
  climbing or descending, asks a second source when the first does not fit, and shows nothing sooner than something wrong.
- Trails that follow the path actually flown, turns included.
- Labels that move out of each other's way when the sky gets busy.
- Airline logos beside the flight, in the tag box and on the large card, if you point it at a collection (none are
  bundled: see [Logos](#logos)).

**Emergencies, anywhere**
- An aircraft squawking 7700 (emergency), 7600 (radio failure) or 7500 is drawn in red with a pulsing ring.
- RadarMASH also keeps watch on the whole world for a 7700. When there is one, a notice flashes with the callsign and
  how far away it is. Press the button and the scope jumps there, map and all, and follows the aircraft; press again
  to come home. It comes home by itself when the emergency is over.

**More than one page**
- **Weather**: conditions now, wind drawn as an arrow round the rim, three days ahead, sunrise and sunset.
- **Airport board**: the arrivals and departures seen for the airport you name, or for the busiest one nearby.
- **Overhead log**: "what was that?" The last few aircraft that passed right over you, with when, how high and where
  they were going.
- Press the button twice to step through the pages, once to come back to the scope. Or have them change on a timer.

<p align="center"><img src="docs/img/pages.png" width="760" alt="The weather page, the airport board and the overhead log"></p>

**It tells you when something interesting turns up**
- A notice when a military aircraft comes into view, or any type on your own list (an A380, a Spitfire, whatever you
  would look up for).
- The range can follow the nearest aircraft by itself, closing in as it approaches.
- The screen can dim at night, by the clock or from sunset to sunrise.

**Control it from anywhere on your network**
- One plain web address does anything the button and most of the settings page can: `http://radarmash.local/api/do?page=weather`.
  Made for a Stream Deck key, a home-automation rule or a shell script. See [Remote control](#remote-control).
- An optional key, so that only things you have given it to can change anything.

**A map of where you are**
- An underlay from standard web map tiles. OpenStreetMap works out of the box with no account or key.
- Dark and green styles made on the device from an ordinary light map, or one that matches the grid's colour, plus
  brightness and a sharper-detail option.
- Use any tile provider you like by pasting in its address.

**Yours to set up**
- One settings page for everything, served by the radar itself. Nothing to install, no app, no account.
- A draggable map to put the radar exactly where it lives.
- Five fonts, from chunky pixels to the typeface Airbus designed for cockpits.
- Every feature has its own switch.
- Settings are stored on the radar and survive restarts and power cuts.
- Remembers up to five Wi-Fi networks and joins the strongest one in range, for a radar that moves between two
  places. One can be saved on the Wi-Fi page before the radar has ever been near it.
- Map tiles and logos are kept on the radar too, so after a restart the picture is back at once and the map servers
  are not asked again.

**Careful with your device**
- Starts **on trial**: until you choose to keep it, any restart or power cycle returns to the firmware you came from.
- The original firmware stays on the device, one tap away.
- Wi-Fi setup through the radar's own hotspot, and a wrong password can never replace details that work.
- Checks the security certificates of the servers it talks to.
- Your position and Wi-Fi details stay on the radar. There is no cloud and no telemetry.

## The settings page

<table>
  <tr>
    <td align="center" valign="top"><img src="docs/img/settings.png" width="430" alt="The settings page: screen options, feature switches, a map for setting the radar's position, data source and map settings"></td>
    <td align="center" valign="top"><img src="docs/img/wifi-setup.png" width="330" alt="The Wi-Fi setup page: nearby networks, network name and password"><br><sub>Wi-Fi setup, reached through the radar's own hotspot</sub></td>
  </tr>
</table>

### Fonts

<p align="center"><img src="docs/img/fonts.png" alt="The same tag box in five fonts: Classic pixel, B612 Mono, JetBrains Mono, Roboto Condensed and VT323"></p>
<p align="center"><sub>Classic pixel · B612 Mono · JetBrains Mono · Roboto Condensed · VT323</sub></p>

## Install

> **Read this first.** The Radar 360's case is sealed and it has no USB data connection, so Wi-Fi is the only way to
> load firmware. RadarMASH is built around never leaving you stuck, but you are replacing the firmware on your own
> device at your own risk. It has been proven on two units so far: model `radar21en`, coming from original firmware
> 0.4.41 and 0.4.51.

1. **Download** [`radarmash-radar21en.bin`](https://github.com/jamielovelock/RadarMASH/releases/latest/download/radarmash-radar21en.bin)
   from the [latest release](https://github.com/jamielovelock/RadarMASH/releases/latest). Use only this app image:
   never a bootloader, partition table or "factory" image.
2. **Upload it** on the original firmware's update page. If the radar has just started, wait a minute first; it
   refuses uploads until it has settled. From a terminal:

       curl -H 'Content-Type: application/octet-stream' --data-binary @radarmash-radar21en.bin http://YOUR-RADAR/api/ota

3. **Join its hotspot.** The screen shows a network called `RadarMASH-xxxx`. Join it from a phone, pick your Wi-Fi and
   enter the password. (If the page does not appear by itself, open `http://192.0.2.1`.)
4. **Open the settings page** at the address the setup page gives you, or `http://radarmash.local`, and drag the map to
   where you are. Aircraft appear within a few seconds.
5. **Live with it for a while.** It is still on trial: pull the plug and you are back on the original firmware.
   When you are happy, press **Keep this firmware** on the settings page.

**Going back.** Before you keep it, restart or power-cycle the radar. After you keep it, the original firmware is still
in the device's other slot: open `http://YOUR-RADAR/stock`, then restart.

**Updating RadarMASH later.** The settings page has an upload button. Be aware of what it does: the RadarMASH you are
running becomes the fallback, replacing the original firmware in the other slot, and the new version starts on trial.

### How it stays recoverable

- It never makes itself permanent. Until you confirm it, the device's own bootloader returns to the previous firmware
  on any reset.
- Left untouched for 30 minutes while on trial, it goes back by itself. Holding the button for 8 seconds does the same.
- Its updater writes only the other slot, and refuses images that are the wrong kind, too big or damaged.
- If it cannot join Wi-Fi it puts up the setup hotspot and keeps retrying the networks it knows. Over that open
  hotspot only the Wi-Fi page can be reached, never the settings or the updater.

## Try it without a radar

The simulator runs the same drawing code on your computer and shows the round screen in a browser, with the same
settings page underneath. You need a C++17 compiler, `make` and `curl` (macOS or Linux).

    make -C sim run

Then open http://localhost:8360. It starts with made-up demo traffic. For real aircraft, set your position on the
settings page, or start it with:

    make -C sim run ARGS="--live --home LAT,LON"

To save a single frame: `sim/radarmash-sim --shot frame.bmp --t 9000 --select 0 --map`

## Where the data comes from

RadarMASH leans on free services run by enthusiasts. Please be gentle with them: the defaults are.

| What | From | Notes |
|---|---|---|
| Aircraft positions | [adsb.fi](https://adsb.fi), [adsb.lol](https://adsb.lol) | Refreshed every 5 seconds by default. If one stops answering, the other is used. |
| Airline and route | [adsbdb](https://www.adsbdb.com), then [hexdb](https://hexdb.io) | Looked up once per flight and checked against the aircraft. |
| Emergency watch | [adsb.fi](https://adsb.fi), [adsb.lol](https://adsb.lol) | Once a minute: is anyone, anywhere, squawking 7700? Can be switched off. |
| Weather and time zone | [Open-Meteo](https://open-meteo.com) | One request every 15 minutes, with your position rounded to about a kilometre. Not asked at all if you set the time zone by hand, switch the weather page off and do not dim by the sun. |
| Map | [OpenStreetMap](https://www.openstreetmap.org/copyright) by default | Its [tile usage policy](https://operations.osmfoundation.org/policies/tiles/) applies. Map data © OpenStreetMap contributors, shown on screen. |

### Logos

RadarMASH contains no airline logos: they are the airlines' trademarks, and not ours to give away. If you have a
collection you are entitled to use, put its address in **Airline logos** on the settings page, with `{icao}` where the
airline's three-letter code goes, for example `https://example.org/logos/{icao}.png`. The radar fetches each logo the
first time it is needed. Clear the box to turn them off.

Some people use community collections, such as
[Jxck-S/airline-logos](https://github.com/Jxck-S/airline-logos)
(`https://raw.githubusercontent.com/Jxck-S/airline-logos/main/flightaware_logos/{icao}.png`). RadarMASH has nothing
to do with them: whether you may use their images is yours to check.

## For developers

| Folder | What it is |
|---|---|
| `core/` | Portable C++: drawing, the radar screen, map, feeds, settings. No hardware dependencies. |
| `sim/` | Desktop simulator. Builds `core/` and serves the screen and settings page to a browser. |
| `firmware/` | Device firmware (PlatformIO, Arduino for ESP32-S3). Builds the same `core/`. |
| `web/` | The settings and Wi-Fi pages, embedded into both the simulator and the firmware. |
| `tests/` | Unit tests for `core/`. |
| `tools/` | Build helpers: image check, page embedding, font conversion. |

Because the simulator and the firmware share one drawing core, a change shows up on your desk in seconds and behaves
the same on the device.

**Build the firmware** with `firmware/build.sh` (needs [PlatformIO](https://platformio.org)). It produces
`radarmash-radar21en.bin` and checks it. No Wi-Fi details are compiled in.

**Tests**

    make test      # unit tests for the drawing code and radar behaviour
    make check     # what CI runs: the tests, then a simulator smoke test

The tests need only a C++ compiler. On every push the pipeline runs them with GCC and Clang under memory and
undefined-behaviour checking, builds the firmware, and checks the image. Pushing a version tag builds the image again and
attaches it to the release, so released images always come from the pipeline, never from someone's laptop.

One test matters more than the rest: the device has no room for a whole frame and draws the screen in narrow strips,
and that must give exactly the same picture as drawing it whole.

**The settings API** is plain JSON, the same on the simulator and the device:

    GET  /api/settings            everything, as one object
    POST /api/settings            any subset, e.g. {"trails": false, "range_km": 80}
    GET  /api/status              what the radar is doing
    POST /api/press, /api/double, /api/hold    the button: one press, two, held
    POST /api/alert-test          pretend there is an emergency for three minutes, to try the notice
    GET  /api/do?name=value&...   remote control, below

Values out of range are clamped and anything unrecognised is ignored, so an old page and new firmware get along.

**Fonts** are bitmaps generated by `tools/make_fonts.py` (needs Pillow) into `core/fonts_data.cpp`, which is checked in.
Only fonts that may be redistributed in converted form under their own name are suitable.

## Remote control

Anything on your network can drive the radar by opening an address. GET, POST and PUT all work, several things can go
in one request, and the reply says what is showing:

    http://radarmash.local/api/do?page=weather
    http://radarmash.local/api/do?page=radar&range=40&map=on
    {"ok":true,"page":"radar","range_km":40,"away":false}

| Name | Values | What it does |
|---|---|---|
| `page` | `radar` `weather` `board` `log` `next` | Show a page |
| `press` | `short` `double` `long` | The same as the button |
| `range` | `10` `20` `40` `80` `160` `next` | Set the range |
| `brightness` | `1` to `100` | Backlight |
| `select` | a callsign | Highlight that aircraft |
| `alert` | `look` `home` `test` | Go to the emergency on offer, come back, or try a pretend one |
| `grid_color` | six hex digits, such as `1aff73` | Colour of the rings, cross lines and sweep (that one is the usual green) |
| any switch | `on` `off` `toggle` | `sweep` `rings` `labels` `altitude` `trails` `fade` `shapes` `auto_cycle` `tag` `card` `map` `declutter` `logos` `clock` `clock_back` `alerts` `visitors` `auto_range` `type_names` `metric` and the rest: the names are the ones in `/api/settings` |
| a few numbers | | `map_style` `map_brightness` `grid_brightness` `max_aircraft` `sweep_seconds` `sweep_glow` `sweep_brightness` `refresh_s` `night` `night_brightness` `units` `page_cycle_s` `overhead_km` |

It deliberately cannot change where the radar is, where its data comes from, or the key: those stay on the settings page.

**The control key.** Out of the box anyone on your network can change settings, as with most home gadgets. Set a key on
the settings page and every change then needs it, as `&key=...` on the address or an `X-Key` header; looking at the
status stays open. It is a simple lock for a home network: it travels unencrypted, like everything else the radar
serves, so do not reuse a password that matters. Forgotten it? Press the radar's button five times quickly.

## Known limits

- Proven on one radar. A second owner's experience would be valuable.
- The emergency watch covers 7700 only, and only what the community feeds can see: no coverage, no alert.
- The airport board and the overhead log only know what the radar has seen since it was switched on, within its range.
- Route checking catches routes that do not fit the aircraft; a wrong route that happens to look plausible still gets through.

## Licence and credits

GPL-3.0-or-later; see `LICENSE`. If you ship a modified RadarMASH, share your changes.

- The firmware links [PNGdec](https://github.com/bitbank2/PNGdec) (Apache-2.0), fetched at build time.
- The fonts in `core/fonts_data.cpp` are bitmaps of B612 Mono, JetBrains Mono, Roboto Condensed and VT323, each under
  the SIL Open Font License 1.1 (see `licenses/`).
- Two bundled files keep their own licences, reproduced inside them: `core/font5x7.h` (Adafruit GFX Library, BSD) and
  `sim/third_party/stb_image.h` (stb, public domain / MIT; simulator only).

RadarMASH is an independent hobby project. It is not affiliated with GeekMagic and contains none of their code, and it
has no connection with the makers of M\*A\*S\*H beyond affection.
