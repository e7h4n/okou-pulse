# Okou Pulse

Subscription display for the Waveshare ESP32-S3-Touch-LCD-3.49B V2. Clone with `git clone --recurse-submodules https://github.com/e7h4n/okou-pulse.git`. Activate ESP-IDF 5.5.4 and run `idf.py build`. The application image is `build/okou-pulse-349.bin`.

## Workspace authorization

The display requests `openid profile offline_access okou:subscription:read user:org:read`. On the first boot after upgrading from the original 0.1.6 firmware, scan the QR code and select the workspace whose subscriptions you want to see. The saved grant is bound to the exact requested scope string. A different binding triggers Device Flow before a cached access or refresh token can be used. A successful login replaces the local cache. Future boots can reuse the matching workspace session.

## Desk orientation

Starting in 0.1.8 the V2 board's QMI8658 accelerometer selects one of two landscape views, 180° apart. Rest the display on a long edge or prop it at an angle. Four consistent readings (about 0.4 seconds) rotate the image and touch coordinates together. Laid flat, the display keeps its last orientation because gravity cannot distinguish an in-plane turn. Tap the clock to reverse the preferred orientation; this preference persists across boots. Automatic rotations do not write to flash. If the accelerometer is unavailable, the manual flip still works.

[Waveshare V2 accelerometer example](https://github.com/waveshareteam/ESP32-S3-Touch-LCD-3.49-V2/tree/1c157e6e8e68b89fd4dc400f46bf1724cb64a57e/ESP-IDF/03_I2C_QMI8658)
