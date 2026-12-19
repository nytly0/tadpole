# Tadpole

A cat toy: a cheap RC car (about ₹800) that I control from a web page on my
phone. Made for my cat, Kaju.

The car is completely stock. An ESP32 "presses" the four buttons on its remote
through transistors, and hosts a small web page with forward, back, left, and
right controls. The range is limited by the car's RF remote which is fortunately
long-range to cover my apartment.

## How

The ESP32 serves a control page over WiFi. Each direction drives an NPN
transistor wired in parallel with the matching button on the stock remote, so a
GPIO HIGH emulates a press. The remote transmits as normal and the car is
unmodified.

The ESP32 runs from USB 5V. The remote is powered from the ESP32's 3V3 rail
through a series diode (about 2.6V at the remote), with a common ground.

## Parts

- Cheap RC car with wireless remote (3 V remote, 3.7 V Li-ion car, about ₹800)
- ESP32 dev board (WROOM)
- 4 NPN transistors
- 4 x 1 kΩ resistors (GPIO to transistor base)
- 4 x 10 kΩ resistors (base to GND; optional but recommended)
- 1 diode (stripe toward the remote)
- Perfboard and female header sockets
- USB cable and phone charger
- Cardboard box, hot glue, and thin wire

## Controls and firmware

- **Controls:** hold a direction to press the matching remote button, release to
  stop. Pins: Forward GPIO 5, Back GPIO 18, Left GPIO 21, Right GPIO 4.
- **Speed:** forward and back are pulsed (400 ms period, 40% default duty, set
  by the slider). Left and right are steady.
- **Auto:** 1 to 3 short moves per burst, then a freeze of 3 s (Playful) to 8 s
  (Calm) from the Energy slider. A manual press cancels it, and it times out
  after 10 minutes.
- **Safety:** opposite directions are interlocked, all outputs start LOW, and a
  500 ms heartbeat failsafe clears outputs if the browser goes silent. **Stop**
  cancels Auto and clears everything.

## Build and flash

Install ESP-IDF and its tools, then open an ESP-IDF command prompt in this
project directory.

- The remote markup is in `main/index.html`, and its browser interactions are
  in `main/app.js`. The `new.css` classless framework and project-specific
  `site.css` theme provide styling. All assets are embedded in the firmware,
  so the page works without a CDN.
- `new.css` is MIT-licensed; see [THIRD_PARTY_NOTICES.md](./THIRD_PARTY_NOTICES.md).

1. Run `idf.py menuconfig` and set your network name and password under
   **Tadpole Wi-Fi**.
2. Build with `idf.py build`.
3. Flash and open the serial monitor with `idf.py -p PORT flash monitor`,
   replacing `PORT` with the ESP32's serial port.
4. Find the assigned IP in the monitor output and open it in a browser on the
   same Wi-Fi network.

The Wi-Fi settings are stored in the local `sdkconfig`. Keep that file private;
it is ignored by Git.

The web server is plain HTTP and has no authentication.
