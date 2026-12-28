# P4 Live Video

**Live cameras on an ESP32-P4 display with ESPHome: four at once with 11 to 17 pictures per second, over ordinary Wi-Fi.**

<p>
<img src="https://img.shields.io/badge/ESPHome-2026.9%2B-000000?logo=esphome&logoColor=white" alt="ESPHome 2026.9+">
<img src="https://img.shields.io/badge/chip-ESP32--P4-E7352C?logo=espressif&logoColor=white" alt="ESP32-P4">
<img src="https://img.shields.io/badge/license-MIT-green" alt="License MIT">
<a href="https://ko-fi.com/mb26dev"><img src="https://img.shields.io/badge/Ko--fi-support-FF5E5B?logo=ko-fi&logoColor=white" alt="Ko-fi"></a>
</p>

The ESP32-P4 has no hardware decoder for H.264 or H.265. The usual way is a stream of JPEG pictures, but every picture is
sent complete, and then the Wi-Fi is the limit. This project sends real video, so only the changes travel. It uses
[ELV1](https://github.com/emresurucu/ELV1), a video codec that Emre Sürücü wrote for the ESP32-S3. I made its encoder live
and got the decoder going on both cores of the P4.

## Screenshots

Read straight from the frame buffer of the display. Test film: *Tears of Steel*.

![Four tiles](https://raw.githubusercontent.com/mb26-dev/esphome-p4-live-video/main/docs/images/four-tiles.jpg)

![Full picture](https://raw.githubusercontent.com/mb26-dev/esphome-p4-live-video/main/docs/images/full-picture.jpg)

## Numbers

Measured on a Guition JC8012P4A1 (10.1", 1280 x 800, chip revision v3, 360 MHz) with an ESP32-C6 for the Wi-Fi.

| | JPEG stream | This project |
|---|---|---|
| Four cameras, 624 x 352 each, good Wi-Fi | just under 8 per second | 11 to 17 per second, 8 to 10 with a lot of movement |
| The same with very weak Wi-Fi (about -90 dBm) | 1 to 4 per second | 10 to 14 per second |
| One camera, 1280 x 720 | about 7 per second | 8 to 13 per second |
| Data for four cameras | 6 to 7 Mbit/s | less than 1 Mbit/s |

The JPEG stream was set to 8 pictures per second, more did not fit through my Wi-Fi. The numbers are from outdoor cameras
running inside my own dashboard. A film is the worst case, because everything moves all the time: with the example
from this repo I get about 8 per second for four tiles and 9 for the full picture.

Now the display is the limit, not the Wi-Fi.

## What you need

- An **ESP32-P4** board with a **MIPI DSI** display and PSRAM. I only have the JC8012P4A1. Other boards should work if ESPHome
  supports their display with `mipi_dsi`, but nobody has tried yet. Tell me if you do.
- A small Linux machine for the server. It turns the camera streams into ELV1. An i5-10500 needs about one core for four
  tiles, and only while the display shows cameras. A container on Proxmox is fine. A Raspberry Pi is untested and probably too slow.
- Cameras that ffmpeg can read (RTSP), or [go2rtc](https://github.com/AlexxIT/go2rtc).

## Installation

### 1. Server

On Debian or Ubuntu:

```bash
apt install git g++ make ffmpeg
git clone https://github.com/mb26-dev/esphome-p4-live-video
cd esphome-p4-live-video/server
make install
nano /etc/p4cam.conf
systemctl enable --now p4cam
```

Or with Docker (untested, I run it as a service):

```bash
cd esphome-p4-live-video/server
cp p4cam.example.conf p4cam.conf    # then edit it
docker build -t p4cam .
docker run -d --name p4cam --restart unless-stopped -v ./p4cam.conf:/etc/p4cam.conf:ro p4cam
```

In the configuration you enter the address of the display and your cameras:

```ini
panel = 192.168.1.60
tile.0 = rtsp://user:password@192.168.1.70/stream2
full.0 = rtsp://user:password@192.168.1.70/stream1
```

A source is an address, a go2rtc stream name or a file. All settings are explained in
[p4cam.example.conf](server/p4cam.example.conf).

### 2. Display

```yaml
external_components:
  - source: github://mb26-dev/esphome-p4-live-video
    components: [p4_live_video]

p4_live_video:
  id: video
  display_id: panel
  rotation: 90
  allow_from: 192.168.1.50    # the server
  tiles:
    - {camera: 0, x: 10, y: 32}
    - {camera: 1, x: 646, y: 32}
    - {camera: 2, x: 10, y: 416}
    - {camera: 3, x: 646, y: 416}
  full_position: {x: 0, y: 40}
```

A complete configuration for the JC8012P4A1 with a selection for Home Assistant is in
[examples/jc8012p4a1.yaml](examples/jc8012p4a1.yaml). Take over its `sdkconfig_options` too, the default network buffers are
too small for video.

| Option | Default | Meaning |
|---|---|---|
| `display_id` | | the `mipi_dsi` display |
| `port` | 8081 | port the server connects to |
| `allow_from` | any | only this address may connect. Behind NAT it is the address of the router |
| `rotation` | 0 | turns the pictures clockwise: 0, 90, 180, 270. Only 90 is tested |
| `tile_size` | 624 x 352 | multiples of 16, at most 245760 pixels. Must match the server |
| `tiles` | | up to four: number of the camera and position of the top left corner, as you see it |
| `full_position` | 0, 0 | where the 1280 x 720 picture goes |
| `show_on_start` | true | show the tiles after the start |

In lambdas:

```cpp
id(video).show_tiles();     // the tiles
id(video).show_full(2);     // camera 2 with 1280 x 720
id(video).hide();           // stop, the server stops working too
id(video).fps(0);           // pictures per second, 0 to 3 = tiles, 4 = full picture
```

## Good to know

- **LVGL:** the video goes straight into the frame buffer. LVGL does not know about it and draws over it, or the other way
  round. Leave the area of the video empty and call `hide()` before you open something on top.
- **The full picture is always 1280 x 720**, so the display needs at least that size.
- **Memory:** about 6 MB PSRAM and 130 KB internal RAM.
- **No sound.**
- **No encryption and no login.** Set `allow_from` and keep the display in a network you trust.
- Fine movement such as leaves may stand still for a moment. Lower `full.still` and `tile.still` on the server if that bothers you.

How it works inside, and what I changed in ELV1: [docs/how-it-works.md](docs/how-it-works.md)

## Problems

| | |
|---|---|
| The display stays black | `journalctl -u p4cam -f` on the server. "panel not reachable": wrong address, or a firewall blocks port 8081 to the display |
| "Connection from ... refused" in the ESPHome log | enter this address in `allow_from` |
| "gives no picture, trying again" | test the source with `ffprobe` on the server |
| "Picture does not fit on the display" | check `rotation` and the positions |

## Credits

- [ELV1](https://github.com/emresurucu/ELV1) by Emre Sürücü, MIT. The codec is his work, this project would not exist without it.
- Test film: *Tears of Steel*, (CC) Blender Foundation, [mango.blender.org](https://mango.blender.org), CC BY 3.0.

ELV1 comes without a patent search. Check that yourself before you use it commercially.

## License

MIT, see [LICENSE](LICENSE).
