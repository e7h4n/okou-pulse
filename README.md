# Okou Pulse

Subscription display for the Waveshare ESP32-S3-Touch-LCD-3.49B V2. Clone with `git clone --recurse-submodules https://github.com/e7h4n/okou-pulse.git`. Activate ESP-IDF 5.5.4 and run `idf.py build`. The application image is `build/okou-pulse-349.bin`.

## Workspace authorization

The display requests `openid profile offline_access okou:subscription:read user:org:read`. On the first boot after upgrading from the original 0.1.6 firmware, scan the QR code and select the workspace whose subscriptions you want to see. The saved grant is bound to the exact requested scope string. A different binding triggers Device Flow before a cached access or refresh token can be used. A successful login replaces the local cache. Future boots can reuse the matching workspace session.
