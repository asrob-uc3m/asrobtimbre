# asrobtimbre

Made for Arduino Nano 33 IoT.

![Wiring](asrobtimbre-wiring.jpg)

## Usage

- Bluetooth via App: <https://github.com/asrob-uc3m/asrob-app/releases>
- Wifi (SSID: asrobtimbre) via browser: <http://192.168.4.1>

## Installation

Install in the Arduino IDE Library Manager (Sketch → Include Library → Manage Libraries...), updating Arduino SAMD Boards to the latest version:

- Rtc by Makuna library
- WiFiNINA by Arduino
- ArduinoBLE by Arduino

Flash NINA-W102 firmware 3.0.0: Plug your Arduino Nano 33 IoT into USB and open Tools - Firmware Updater. Select your board's port, choose firmware version 3.0.0, and click Update Firmware.