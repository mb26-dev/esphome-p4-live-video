# How it works

## The way of a picture

    camera -> (go2rtc) -> ffmpeg -> p4cam -> Wi-Fi -> ESP32-P4: two decoders -> PPA -> display

p4cam connects to the display, not the other way round. So a display in a separate IoT network needs no way into your
main network. p4cam then waits. Only when the display asks for a camera does it start ffmpeg and the encoder.

## What was changed in ELV1

ELV1 was made for films: the encoder looks at many pictures ahead and takes its time. Here it has to be live.

**Encoder** (`server/elvenc.cpp`, `server/p4cam.cpp`)

- Only I and P pictures, no look-ahead, one reference picture.
- `try_still()`: if one of the merge candidates is close enough, the block is skipped and nothing else is looked at. In a
  typical camera picture that is 80 to 90 % of all blocks. This and a smaller motion search made it about five times faster.
- Quarter-pixel planes are only built when something moved.
- The full picture is cut into four strips. Each is a video of its own, so four cores can encode them.

**Decoder** (`components/p4_live_video/elv_dec.h`)

- `moved` says which blocks differ from the last picture.
- `history` keeps that for three pictures. The decoder writes into a ring of three pictures, so if a block did not change
  for that long, the memory already holds the right pixels and nothing is written. PSRAM is the bottleneck, this helps a lot.
- The result stays identical to the plain decoder, bit for bit. `tests/decoder_test.cpp` checks that.

**On the ESP32-P4** (`components/p4_live_video/`)

- One decoder per core. Tiles 0 and 2 and strips 0 and 2 run on core 0, the others on core 1.
- Only changed blocks are packed for the PPA. It converts the colours and turns the picture in one step, straight into the
  frame buffer of the display, and only in the bands where something changed.

## Protocol

One TCP connection, port 8081. The display listens, p4cam connects.

Display to p4cam, 4 bytes each:

| Bytes | Meaning |
|---|---|
| `'S' slot camera kind` | start a camera, kind 0 = tile, 1 = full picture |
| `'X' slot 0 0` | stop |
| `'A' slot 0 0` | picture shown, the next one may come |
| `'K' slot 0 0` | picture damaged, send a complete one |

p4cam to display: `'V' slot camera strip`, length (32 bit, little-endian), then an ELV1 frame (10 byte header and data).

At most three pictures are on their way at a time. When the Wi-Fi or the display is slow, p4cam leaves out camera
pictures *before* encoding them. So the picture stays live and nothing piles up.

There is no encryption and no login. `allow_from` limits who may connect. Keep the display in a network you trust.
