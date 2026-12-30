# Solstice

Solstice runs a camper’s electrical controls on an ESP32-S3. It monitors the battery, coordinates charging and switches between Line Power and the inverter. The controller keeps working and recording when you close the Windows app or browser.

## [Download for Windows x64 — Installer (.exe)](https://github.com/zachburt-ui/Solstice/releases/download/v4.3.3/Solstice-Setup-4.3.3.18-x64.exe)

Solstice v4.3.3 · Build 18 · 3.3 MiB

Run the installer to add Solstice to your Start menu. This build is unsigned, so Windows may show **Unknown publisher**.

[Windows ZIP](https://github.com/zachburt-ui/Solstice/releases/download/v4.3.3/Solstice-Windows-x64-4.3.3.18.zip) · [Checksums](https://github.com/zachburt-ui/Solstice/releases/download/v4.3.3/SHA256SUMS.txt) · [Release notes](https://github.com/zachburt-ui/Solstice/releases/tag/v4.3.3) · [User guide](Firmware/Documents/USER_GUIDE.md) · [Wiring](Firmware/Documents/USER_GUIDE.md#wiring) · [Troubleshooting](Firmware/Documents/USER_GUIDE.md#troubleshooting)

![Solstice dashboard showing solar chargers, battery, DC loads, AC supply and quick controls with simulated readings](assets/overview.png)

[How Windows, firmware and the web dashboard stay aligned](BUILDING.md#keeping-windows-firmware-and-the-web-dashboard-aligned)

## Try it without equipment

Download the [dashboard preview](https://github.com/zachburt-ui/Solstice/releases/download/v4.3.3/Solstice-Dashboard-Preview.html). Save the HTML file and open it locally in a browser. It uses simulated devices and measurements. The screenshots on this page use the same preview.

## Connect a camper

1. Start with a controller running compatible Solstice firmware. For a new installation, read [First installation](Firmware/Documents/USER_GUIDE.md#first-installation) and check the [terminal assignments](Firmware/Documents/USER_GUIDE.md#board-io-and-status) against your panel.
2. Connect the controller and PC to the same trusted network. Start **Solstice** on Windows. The app first tries `http://solstice.local/`. Use **Ctrl+L** to enter your controller’s private IPv4 address. In a browser, open the controller’s address directly.
3. Open **Settings → Devices**. Add the battery monitor, meters and chargers one at a time. Confirm the device readings and set the battery limits before enabling automatic operation.
4. Follow the [installation checks](Firmware/Documents/USER_GUIDE.md#installation-checks). Press **F1** in Windows for the complete offline guide.

**Windows x64** comes as a per-user installer or a ZIP. For the ZIP, extract all files together and run `Solstice.exe`. Both use the Microsoft Edge WebView2 Runtime. The Windows app includes its own interface. It connects directly to the controller for live data.

## Equipment and connections

| Equipment | Connection |
| --- | --- |
| Waveshare ESP32-S3-POE-ETH-8DI-8RO | Ethernet, Wi-Fi, microSD, eight digital inputs and eight relay outputs |
| JBD battery management system | Bluetooth for pack, cell and temperature readings. Heater functions require a verified matching battery profile. |
| Victron SmartSolar and SmartShunt | Bluetooth. Supported SmartSolar devices can also use VE.Direct USB. |
| Morningstar TriStar and ProStar | [Modbus TCP](Firmware/Documents/USER_GUIDE.md#ethernet-and-modbus-tcp) directly or through an EMC-1. ProStar can also use UMC-1 USB. |
| PZEM-016, PZEM-017 and supported temperature sensors | [RS-485 and Modbus RTU](Firmware/Documents/USER_GUIDE.md#rs-485-and-modbus-rtu) |
| Inverter and Line Power contactors, DC loads, fan, furnace and switched chargers | Assigned control outputs and separate feedback inputs where fitted |

[Active and Storage](Firmware/Documents/USER_GUIDE.md#operating-modes) set the overall operating mode. **Auto** on an equipment card lets Solstice run that device. **Controls → Relays** provides direct individual switches for supervised testing. In Manual, a relay can operate without the normal automatic protections. Use the equipment controls for ordinary operation.

On Line Power, Solstice can pause the [AC charger](Firmware/Documents/USER_GUIDE.md#operate-the-ac-charger) to give appliances priority. Once there’s enough spare current for the configured restart delay and the battery can accept a charge, Solstice switches the charger back on. Some chargers take time to start. Check charging current to confirm power is flowing.

| Battery | Solar |
| --- | --- |
| ![Battery state, charge history and cell spread](assets/battery.png) | ![Solar power, controller status and daily production](assets/solar.png) |

## Build and installation boundaries

This release includes Windows build 18, the local preview, documentation and the [firmware source](Firmware). A bare board needs a separate firmware build, site-specific wiring checks and its own update and management keys. No paired controller image, private key or settings backup is distributed.

The wiring tables show an example installation. A qualified installer should check the mains circuits, contactors, protective devices and feedback for your panel. Keep the controller on a trusted private network. Use a private VPN for remote access. Do not forward the controller’s HTTP port to the internet.

See [Building and checking Solstice](BUILDING.md) and [Protecting installation data](SECURITY.md).
