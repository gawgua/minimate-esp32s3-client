# Minimate ESP32-S3 client

Use an ESP32-S3 DevKitC-1 N16R8 (16 MB flash, 8 MB OPI PSRAM), an INMP441 breakout, a 2.0" ST7789 SPI TFT (GMT020-02-7P, 240×320), a MAX98357A I2S amplifier with a 4–8 Ω speaker, a push button, and a USB cable. Press the button to start and stop recording, hear the spoken reply, and see a face for each state and reply on the TFT. Serial Monitor commands still work as a backup.

### Pinout

GPIO numbers are the labels printed on the board, not header positions. The board's **3V3** pin powers the microphone and the TFT. Its **5V** pin powers the amplifier and is live only while USB is plugged in. All grounds are shared.

| Component | Pin | Connect to | Notes |
| --- | --- | --- | --- |
| ST7789 TFT | VCC | **3V3** | Not 5 V |
| ST7789 TFT | GND | GND | |
| ST7789 TFT | SCL | GPIO 12 | SPI SCLK |
| ST7789 TFT | SDA | GPIO 11 | SPI MOSI, not I2C |
| ST7789 TFT | RES | GPIO 8 | Reset, active low |
| ST7789 TFT | DC | GPIO 9 | Data/command |
| ST7789 TFT | CS | GPIO 10 | Chip select |
| INMP441 | VDD | **3V3** | 3.3 V only. 5 V damages it |
| INMP441 | GND | GND | |
| INMP441 | L/R | GND | Left slot, `MIC_SLOT = 0` |
| INMP441 | SCK | GPIO 4 | `MIC_SCK`, BCLK |
| INMP441 | WS | GPIO 5 | `MIC_WS`, LRCLK |
| INMP441 | SD | GPIO 6 | `MIC_SD`, data out of the mic |
| MAX98357A | VIN | **5V** | Power input only |
| MAX98357A | GND | GND | |
| MAX98357A | BCLK | GPIO 15 | `SPEAKER_BCLK` |
| MAX98357A | LRC | GPIO 16 | `SPEAKER_LRC` |
| MAX98357A | DIN | GPIO 7 | `SPEAKER_DIN` |
| MAX98357A | SD | Leave unconnected | Shutdown/channel select, not the mic's SD. The pull-up selects mono (L+R)/2 |
| MAX98357A | GAIN | Leave unconnected | 9 dB |
| MAX98357A | + / − | Speaker | Screw terminals. Don't connect either to GND |
| Push button | One corner | GPIO 14 | `BUTTON_PIN`, `INPUT_PULLUP`. Reads LOW when pressed |
| Push button | Opposite corner | GND | Leave the other two legs unconnected |

No GPIO is used twice. Free for expansion: 1, 2, 13 (SPI MISO, unused), 17, 18, 21, 38–42. Avoid 35–37 (OPI PSRAM), 26–32 (internal flash and PSRAM), 0, 3, 45 and 46 (strapping), and 19–20 (USB).

- **Capacitors.** Put a 470 µF electrolytic across the MAX98357A's VIN and GND, long leg to VIN, striped side to GND. Put a 0.1 µF (104) ceramic near the power pins of the mic and the TFT.
- **USB power.** The amplifier can draw peaks of about 650 mA at full volume, and the ESP32 with Wi-Fi about 300 mA more. A 500 mA USB 2.0 port can't supply that, so the board may reset while speaking with `brownout` in the device log. Use a charger rated 2 A or more, and lower `SPEAKER_VOLUME` if it still resets.
- **Easy to mix up.** The INMP441's SD is its data output on GPIO 6. The MAX98357A's SD is a shutdown pin and stays unconnected. The TFT's SDA and SCL are SPI lines.
- **Breadboard.** Unplug USB before changing wires.
- **Flashing.** Powered from the USB-UART port alone, the board can crash in a loop once Wi-Fi and the faces start (reset reasons `crash` and `watchdog` in the device log). Keep the external 5 V supply connected while it runs; it can stay connected while flashing.
- **Display.** The sketch drives the ST7789 over SPI at 40 MHz. Use `diagnostics/tft_check` to test the TFT wiring.

The display pins and the button pin are constants at the top of the sketch. The speaker pins and `SPEAKER_VOLUME` are in `config.h`.

1. In Arduino IDE, install **esp32 by Espressif Systems** (3.x) in Boards Manager and **WebSockets by Markus Sattler** and **Adafruit ST7735 and ST7789** (with its Adafruit GFX dependency) in Library Manager.
2. Copy `config.example.h` to `config.h` in this folder. Set your 2.4 GHz Wi-Fi credentials and the FastAPI host’s LAN IP in `ASR_HOST`. Use the IP alone and set `ASR_PORT` if it differs from 8000. Change the GPIO constants if your board uses different pins.

   If you already copied an earlier config, set `MIC_SCK = 4`, `MIC_WS = 5` and `SPEAKER_DIN = 7` to match the wiring above, and copy any missing `SPEAKER_*` lines from `config.example.h` into it. The sketch doesn't compile without them.
3. Start the ASR server and wait for readiness. Keep the ESP32 and server on a network that allows the device to reach the server port.
4. Open `minimate-esp32s3-client.ino`, select your ESP32-S3 board and port. Under **Tools → PSRAM**, choose **OPI PSRAM** for N8R8 and N16R8 modules or **QSPI PSRAM** for N8R2 modules. Under **Partition Scheme**, choose **16M Flash (3MB APP/9.9MB FATFS)**. Then upload. Upload and read Serial through the USB-C port labeled **UART**, with **USB CDC On Boot** set to **Disabled**.
5. Wait for the idle face on the TFT. Press the button. When the listening face appears, speak for up to five seconds. Press again after at least 0.4 seconds to stop early, or let the bar under the face fill. The thinking face shows while the server works. The speaker then plays the reply while the reply face shows, and the face stays three seconds longer before the idle face returns. Press the button during a reply to stop it. In Serial Monitor at **115200 baud**, **r** and **s** do the same as the button, and the intent ID and name are printed.

The sketch selects the microphone's I2S slot, sends 16 kHz mono PCM16 as binary WebSocket messages to `/ws/asr`, then sends text `END`. Use `MIC_SLOT = 1` only if the microphone’s L/R pin is wired to 3V3. Connection loss drops the current recording. Wait for the reconnect message before trying again.

Each successful reply sends the spoken reply as 16 kHz PCM16 binary chunks, then a plain-text ID from the sketch's `IntentId` enum. The sketch buffers the audio in PSRAM, up to the server's 15 s limit, and plays it on the MAX98357A once the ID arrives. A separate FreeRTOS task feeds the I2S DMA so the screen keeps drawing. The I2S clock runs only during playback, so the amplifier shuts itself down between replies. `SPEAKER_VOLUME` scales the samples, 60% by default. Without PSRAM the buffer holds 3 s, the rest of a longer reply is dropped, and the device log says so. A disconnect during playback doesn't cut the reply. The dashboard's **Reply** track plays the same audio. `-1` means no intent, and the reply asks the user to repeat. If you use a new checkpoint with a different class order, update the enum to match its `id2label`.

## Focus timer

Say "bắt đầu hai mươi lăm phút" and the board counts down on the TFT: a teal ring that unwinds clockwise from 12 o'clock around `HH:MM:SS`, with the hours in yellow, minutes in green and seconds in blue. Starting without a time gives 5 minutes, and the longest session is 1 hour. Also say "tạm dừng", "tiếp tục", "dừng" or "còn bao lâu". The board owns the timer, so it keeps counting if the server restarts. Pausing blinks the digits. At zero the ring flashes and the speaker beeps four times, and the countdown clears after 8 seconds.

Holding the button for 5 seconds cancels a running or paused session. While a session is active the button acts when you release it, so a long hold never starts a recording. With no session it acts on press, as before.

The board sends `CAP focus` after it connects and `FOCUS <idle|running|paused> <seconds left>` before each `END`. The server answers a focus command with a `FOCUS start <seconds>`, `FOCUS pause`, `FOCUS resume` or `FOCUS stop` text frame **before** the reply audio. The sketch does not treat it as the end of the reply. Keep `FOCUS_MAX_SECONDS` equal to `MAX_FOCUS_SECONDS` in the server's `app/focus.py`.

| ID | Intent |
| --- | --- |
| 0 | `check_focus_session` |
| 1 | `focus_session_control` |
| 2 | `greeting` |
| 3 | `open_question` |
| 4 | `out_of_scope` |
| 5 | `repeat_response` |
| 6 | `schedule_reminder` |

## Reminders

Say "nhắc mình tám giờ tối mai học bài" and the server saves the reminder and says when it will remind you. When it is due, the board plays a short chime and "Đến giờ rồi. Nhắc bạn: học bài." with the speaking face, even if nobody pressed the button. Also say "xem các lời nhắc" to hear them, or "xóa lời nhắc học bài" and then "đồng ý" to delete one. Any of the server's intent models works.

The board sends `CAP remind` after it connects. A due reminder arrives as `REMIND <id>`, the audio as binary chunks, then `REMIND END`, and is played from the same PSRAM buffer as a reply. The board takes it only when idle: no recording, reply, alarm or pending alarm. It answers `REMIND OK <id>` when it starts playing, or `REMIND BUSY <id>` when it can't, and the server tries again 15 s later. A recording that starts while a reminder is still arriving wins, and the reminder is reported busy. Press the button during a reminder to stop it, as with a reply.

### Logs without USB

Every log line goes to Serial at 115200 baud and to the server, so you can watch it at `http://127.0.0.1:8000/dashboard` under **Device log** when the board runs on external 5 V. Lines start with the device's uptime. The sketch keeps the last 24 lines while Wi-Fi or the server is down and sends them once it reconnects. If more lines were dropped, it reports how many. The first lines after boot give the reset reason (for example `brownout, check the 5 V supply`), and the Wi-Fi IP and RSSI once Wi-Fi connects.

### Faces

The TFT shows one of 16 expressions from `minimate_expr_v6.h` (Figma "v6 · Playful"). Each is a row of numbers: body shape and size, eyes, mouth, eyebrows, blush, icon and two colours (`c1`, `c2`). `face_render.h` draws it:

- **Background:** a pastel of the body colour, `c1` mixed 72% toward white, across the whole screen including the strip under the face.
- **Body:** 2×3-px cells with the glyphs `#`, `X` and `*` in turn, inside the body shape, in a top-to-bottom gradient of the deepened `c1` and `c2`. Cells within about 4 px of a face stroke, and the icon corner, stay empty, which gives the features a light outline.
- **Face:** 3×3-px cells in a dark tint of `c1`, the nose in its own colour, pink blush. Face sizes are design units × 1.55.
- **Icon:** top right, in the deepened `c2`.

| When | Face |
| --- | --- |
| Ready | IDLE |
| Recording | LISTENING; the eyes grow with your voice |
| Waiting for the server | PROCESSING; the petals turn |
| Reply | The server's `FACE <name>`, else by intent: 0 CHECK_FOCUS, 1 SPEAKING, 2 GREETING, 3 ANSWER, 4 UNSUPPORTED, 5 REPEAT, 6 REMINDER_SET, `-1` UNCLEAR. The mouth opens with the loudness of the reply |
| A due reminder plays | REMINDER_SET |
| Mic, send, speaker, timeout, or unexpected reply | ERROR, for 3 s |

**Motion.** A new face blends from the old one over 300 ms: the body outlines morph, numbers and colours mix, and eyes, mouth and icon switch halfway. On every face, dot and ring eyes blink for 160 ms every 2.5–5.5 s and the face bobs ±1.5 px over 3 s. While recording, those eyes grow up to 35% with the microphone level (half the peak-to-peak of each 50 ms chunk, which ignores the INMP441's DC offset). While a reply plays, the mouth becomes an open mouth whose height follows the RMS of the 20 ms the speaker is playing.

**Drawing.** The frame is rendered in PSRAM (320×232 RGB565, 148 KB) and copied 8 rows at a time into internal RAM for SPI at 40 MHz; SPI reading PSRAM directly crashed the board with a cache fault while Wi-Fi wrote to flash. A full frame, which redraws the body, takes about 170 ms and happens when the face changes, during a blend, and every 120 ms for PROCESSING. Blink, bob, voice and mouth redraw only the face area, about 114×126 px, every 66 ms in about 50 ms. The bottom 8 rows hold the recording bar, in the face's stroke colour. The device log reports both draw times once after boot.

The board sends `CAP face` after it connects; the server then sends `FACE <name>` before each reply's audio, for example `reminder_list`, `success` or `focus_start`, so replies that share an intent ID still get the right face. The names, in table order, are `idle`, `listening`, `processing`, `speaking`, `error`, `greeting`, `success`, `focus_start`, `focus_cancel`, `check_focus`, `reminder_set`, `reminder_list`, `repeat`, `answer`, `unclear`, `unsupported`; an unknown name is ignored, and the hint is cleared when a new recording starts. To change what an intent shows without a server hint, edit `INTENT_FACES`.

The design file's rows have no commas between them; the copy here adds them. Its comments give the drawing rules only briefly, so the gaps are filled in `face_render.h`: the glyph patterns, eyebrows, icons, the pastel background, and the motion above. The design frame is centred at (150,128); the panel's face area is centred at (160,116). To see all 16 on a PC before flashing:

```sh
python tools/preview_expr.py minimate_expr_v6.h preview.png
```

The sketch is about 1.2 MB, 37% of the 3 MB app partition. `face_frames_320x240.h`, `face_frames_128x64.h` and their `tools/make_*_faces.py` belong to the old frame-based faces and are no longer included.

### Check the microphone

Open [inmp441_check.ino](diagnostics/inmp441_check/inmp441_check.ino) as a separate sketch. Upload it and open Serial Monitor at 115200 baud. It prints how much the left and right samples varied over each second. Compare a quiet second with a second when you speak close to the mic. With L/R wired to GND, the left value should rise when you speak. With L/R wired to 3V3, watch the right value and set `MIC_SLOT=1` in the streaming sketch.

If neither slot reacts to speech, check 3V3 and common ground, confirm L/R is tied to a rail, and match SCK, WS, and SD to the GPIOs in the diagnostic sketch. Enable USB CDC On Boot if using native USB and no serial output appears. Reupload the streaming sketch after testing.

If the span stays zero, check `nonzero` and `changing`. A zero `nonzero` count means every raw I2S word was zero. A nonzero `changing` mask with zero span means some raw bits varied below the PCM16 bits the streaming sketch keeps.

[Arduino ESP32 I2S API](https://docs.espressif.com/projects/arduino-esp32/en/latest/api/i2s.html) · [INMP441 datasheet](https://invensense.tdk.com/wp-content/uploads/2015/02/INMP441.pdf) · [MAX98357A datasheet](https://www.analog.com/media/en/technical-documentation/data-sheets/MAX98357A-MAX98357B.pdf) · [Arduino WebSockets](https://github.com/Links2004/arduinoWebSockets)
