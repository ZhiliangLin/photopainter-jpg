# photopainter-jpg

Firmware for the Waveshare PhotoPainter that reads JPEGs straight off the SD card.

The stock firmware only shows 24-bit BMPs in the exact panel palette, so every photo **has to go**
through Waveshare's converter tool first. For me it was not handy at all, so I've decided to get rid of the converter tool & enable support for JPG natively.

So now you have to: put `.jpg` files in `pic/`, done. 
No WiFi, no app, no cloud.

> **This fork adds USB control** — the frame can also be driven from a PC over USB, no card
> swapping. See [Control it from your PC](#control-it-from-your-pc). Everything else is unchanged
> from [upstream](https://github.com/VlexWest/photopainter-jpg).

![The frame showing a JPG photo straight off the SD card](docs/frame.jpg)

## Flash it

1. Grab `photopainter-jpg.uf2` from [Releases](../../releases).
2. Hold **BOOT**, plug in USB, release. A drive called `RPI-RP2` shows up.
3. Copy the `.uf2` onto it. The frame reboots on its own. Done.

> **In this fork the firmware is called `epd.uf2`**, and the upstream release above does *not*
> contain the USB commands below. Grab this fork's own release, or build it yourself — the file
> lands in `build/epd.uf2`.

## Use it

Put your photos in a folder called `pic` on the SD card:

```
pic/
  IMG_0234.jpg
  mum.jpg
  cat.bmp
```

Any size, any aspect ratio, straight from a phone. 
The frame picks the next one every 24 hours, sorted by filename. BMPs still work like before.
You can manually enforce a change by clicking the "NEXT" button on your photopainter.

## Control it from your PC

*Added in this fork. Upstream only ever reads the card at boot.*

Plug the frame into USB and it also enumerates as a serial port. On Windows it's the **USB Serial
Device (COMx)** in Device Manager (VID:PID `2E8A:000A`); on Linux `/dev/ttyACM0`, on macOS
`/dev/cu.usbmodem*`. The baud rate is ignored — CDC doesn't use one, so any value opens the port.

The protocol is plain ASCII, one command per `\r\n` line, one reply per command (`OK ...` or
`ERR ...`). Commands are case-insensitive. Send a command, wait for its reply, then send the next.

| Command | Does |
|---|---|
| `PING` | Answers `OK PONG`. Handy for finding the right port. |
| `LIST` | `OK LIST <n>`, then one `<i> <path>` line per picture, then `END`. |
| `RESCAN` | Re-reads `pic/` off the card. Answers `OK RESCAN count=<n>`. |
| `SHOW <n>` | Puts picture `n` on the panel (1-based, sorted by filename). Takes ~35 s. |
| `NEXT` / `PREV` | Steps to the next / previous picture. Answers `OK SHOW <n> <path>`, exactly like `SHOW` — not `OK NEXT`. |
| `INFO` | `OK INFO count=… index=… cur=… vbat=… card=…` |
| `PUT <path> <bytes>` | Uploads a file — see below. |
| `DEL <path>` | Deletes a file. |
| `BOOT` | Reboots into BOOTSEL (the `RPI-RP2` drive) without unplugging anything. |
| `HELP` | One-line reminder of the list above. |

`INFO` says what the frame is holding: `count` pictures in the index, `cur` is the one on the panel,
`index` is the one it will show next, `card` is 1 when the SD card mounted.

### Uploading a picture

`PUT` announces the file, waits for `READY`, then swallows exactly that many raw bytes — no
encoding, no line endings, straight from the file:

```
-> PUT pic/IMG_0234.jpg 2052327\r\n
<- READY PUT 2052327\r\n
-> <2052327 bytes of JPEG, raw>
<- OK PUT pic/IMG_0234.jpg 2052327\r\n
```

Then `RESCAN` (or the frame won't see the new file) and `SHOW <n>` to put it up.

Minimal pyserial script:

```python
import serial

s = serial.Serial('COM3', 115200, timeout=0.2, write_timeout=30)  # your port

def cmd(c, limit=10.0):
    s.write(c.encode() + b'\r\n'); s.flush()
    buf, i = b'', 0
    while not (b'OK' in buf or b'ERR' in buf):
        buf += s.read(4096)
        if (i := i + 1) > limit * 5: break      # SHOW needs a much bigger limit
    return buf.decode(errors='replace')

data = open('1.jpg', 'rb').read()
s.write(b'PUT pic/1.jpg %d\r\n' % len(data)); s.flush()
buf = b''
while b'READY' not in buf:                      # never send bytes before READY
    buf += s.read(256)
s.write(data); s.flush()
while b'OK PUT' not in buf:                     # wait for the bytes to land
    buf += s.read(256)

print(cmd('RESCAN', 8))
print(cmd('LIST', 3))
print(cmd('SHOW 1', 90))                        # ~35 s to refresh, ~43 s for a 12 MP shot
```

### Things that bite

- **`PUT` is capped at 4 MB.** Phone photos are frequently bigger — re-export them smaller.
- **`RESCAN` after every upload and delete.** `LIST` and `SHOW` keep using the old index until you
  do, and a deleted file stays in it.
- **`SHOW` takes ~35 s**, ~43 s for a 12 MP photo, roughly 30 s of which is the panel itself, which
  is physics. The frame answers nothing meanwhile; commands sent during a refresh queue up and run
  afterwards.
- **Don't pipeline.** After a `PUT` the firmware flushes leftover input for 30 ms, so a command sent
  too early loses its first characters. Wait for each reply.
- **`SHOW` answers `OK` even when the decoder fails.** A corrupt or progressive JPEG gets an error
  message drawn on the panel and still returns `OK SHOW 1 pic/x.jpg`. `OK` alone doesn't mean the
  picture is up.
- **Out-of-range numbers get clamped, not rejected**: `SHOW 999` on a three-picture card shows the
  third and answers `OK SHOW 3 …`.

## What it does to your photos

- Scales down & center-crops to 800×480, so the picture fills the panel
- Portrait photos get turned 90°, so they **fill** the panel too, you can turn the frame on its side.
  *If they end up rotated the wrong way for you, flip `PORTRAIT_CW` in `lib/GUI/GUI_JPGfile.c`.*
- Reads EXIF orientation, so phone pictures aren't sideways
- Floyd-Steinberg dithering against the colours the panel actually produces, not the ideal RGB
  values. Skin tones & skies come out noticeably better than with a naive palette match.

A 12 MP photo takes about 15 seconds to decode, plus the ~33 seconds the panel needs to refresh.
The RP2040 runs at 250 MHz for this.

![a DARK photo with a sunset gradient on the panel](docs/frame-dark.jpg)

Seven colours & a dusk sky is about the hardest thing you can ask of this panel but it holds up!

## Change the interval

In `main.c`:

```c
alarmTime.hours += 24;      // every 24 hours
// alarmTime.minutes += 30; // every 30 minutes
```

Then rebuild.

## Build it yourself

You need the [Raspberry Pi Pico extension](https://marketplace.visualstudio.com/items?itemName=raspberry-pi.raspberry-pi-pico)
for VS Code — it installs the SDK & the ARM toolchain for you. Open the folder, run
**Raspberry Pi Pico: Import Project**, then **Compile**. The `.uf2` lands in `build/`.

From a terminal it's the usual:

```sh
cmake -S . -B build -G Ninja
ninja -C build
```

## Which hardware

Waveshare sells several frames called PhotoPainter. This one is for the original
[PhotoPainter](https://www.waveshare.com/photopainter.htm): RP2040, 7.3" 7-colour ACeP panel.

| Model | |
|---|---|
| PhotoPainter (RP2040) | this one |
| PhotoPainter (B) — Pico 2, Spectra 6 | small port, see below |
| ESP32-S3-PhotoPainter | no & it doesn't need one — that firmware already decodes JPEG |
| RPi Zero PhotoPainter | no, that one runs Linux, where Pillow does the job in ten lines |

Porting to the (B) is not much work: the pinout is the same, so it comes down to swapping
`lib/e-Paper` for its `EPD_7in3e` driver, setting `PICO_BOARD pico2` & rewriting `PAL[]` in
`lib/GUI/GUI_JPGfile.c` for the six Spectra colours -> no orange & the indices are different.
Open an issue if you have one & want to try it, I don't have the hardware here.

## Limits

- Baseline JPEG only. Progressive JPEGs get a message on the panel instead of garbage. Phone and
  camera photos are baseline; *some web downloads aren't*.
- No HEIC. Export as JPEG.
- 8.3 filenames are safest. Long names work but FatFs is picky about some characters.

## Credits

Built on Waveshare's [PhotoPainter firmware](https://github.com/waveshareteam/PhotoPainter) and
ChaN's [TJpgDec](http://elm-chan.org/fsw/tjpgd/). Panel colour values borrowed from Pimoroni's Inky
library, which has clearly spent more time staring at these things than I have.

---

Built by [Alexander West](https://thewest.cc/?utm_source=github&utm_medium=readme&utm_campaign=photopainter-jpg).
