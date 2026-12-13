# Tadpole

ESP32 web remote. Hold a direction button to set its pin HIGH; release to set it LOW. Directions can be combined.

Pins: Forward D5, Backward D18, Left D21, Right D4.

Set Wi-Fi details in `idf.py menuconfig` under **Tadpole Wi-Fi**, then run:

```sh
idf.py build
idf.py -p PORT flash
```

Keep `sdkconfig` private; it contains your Wi-Fi credentials and is excluded from Git.
