# FortCluckGateway (ESP32)

Takes alerts from the Nucleo over a serial link and posts them to your phone (ntfy) and, for urgent ones, to Alexa (Voice Monkey). It confirms an alert only after it was posted, so a Wi-Fi outage delays alerts but loses none.

## Wiring

| ESP32 | Nucleo |
|---|---|
| GPIO16 (RX, often labelled RX2) | PC10 = CN7 pin 1 |
| GPIO17 (TX, often labelled TX2) | PC11 = CN7 pin 2 |
| GND | GND |

Power the ESP32 from its own USB cable. If your board is an ESP32-WROVER (has PSRAM), an S3 or a C3, GPIO16/17 may be taken or missing: pick two free pins and change `kLinkRx`/`kLinkTx` at the top of the sketch.

## Set up, in this order

1. **Board package.** Arduino IDE → Boards Manager → install **esp32 by Espressif Systems**. Board: **ESP32 Dev Module**. If upload sits at "Connecting...", hold the BOOT button until it starts.
2. **ntfy (phone).** Install the ntfy app, tap +, and subscribe to a hard-to-guess topic name. Put the same name in `NTFY_TOPIC` in `secrets.h`.
3. **Wi-Fi.** Put a 2.4 GHz network in `WIFI_SSID`/`WIFI_PASS`. A phone hotspot works (iPhone: turn on Maximize Compatibility).
4. **Upload, then open the Serial Monitor at 115200.** You should see `Wi-Fi: connected`. Type `p`: your phone should get a test notification.
5. **Voice Monkey (Alexa).**
   - Enable the Voice Monkey skill in the Alexa app and sign in at app.voicemonkey.io with your Amazon account.
   - Speakers → **Add New Speaker**, name it after your Echo, **Create Speaker**.
   - In the Alexa app: More → Routines → +. When this happens: Smart Home → Alexa Voice Monkey v3 → VM Speakers → your Speaker. Action: Skills → Voice Monkey. From: your Echo. Save.
   - Click **Test** on the Speaker in the console: the Echo should talk.
   - API Tokens → Create Token → copy it into `VM_TOKEN`.
   - For `VM_DEVICE`, open `https://api-v3.voicemonkey.io/devices?token=YOUR_TOKEN` in a browser and copy your Speaker's ID.
   - Upload again and type `v` in the Serial Monitor: Alexa says "Fort Cluck gateway test".
6. **Wire it to the Nucleo** and press `a` in the Nucleo's Serial Monitor. Phone and Alexa both go off, and the Nucleo prints `gateway: alert #N delivered`.

Leave `VM_TOKEN` and `VM_DEVICE` empty to run with phone alerts only.

## What it prints

Each alert shows up with what happened to it, e.g.

```
alert #4 (urgent): Coop door jammed. Motor is off. Please check the door.
  phone (ntfy): sent
  Alexa (Voice Monkey): sent
  -> Nucleo: K,4*B4
```

`s` prints a one-line status: Wi-Fi, last delivered number, counters.

## Rules it follows

- **Exactly once.** The last delivered alert number is kept in flash. A resend (number already delivered) is confirmed again and not posted. A gap gets an `S` reply so the Nucleo renumbers.
- **No Wi-Fi, no confirm.** The Nucleo keeps the alert and resends it every 8 s.
- **Alexa can't block the phone.** If the phone post worked but Alexa failed, the resend skips the phone. After 3 failed Alexa tries the alert counts as delivered.
- **Certificates.** `setInsecure()` skips HTTPS certificate checks, which keeps the sketch simple. For a real install, load the CA certificate instead.

`gw_proto.h` must be identical to the copy in the FortCluck sketch.

Don't hand in `secrets.h` with your real password and token in it.
