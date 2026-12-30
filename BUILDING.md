# Building and checking Solstice

Run these commands in PowerShell from the root of a clean checkout. They use the source tree only. The desktop build is for Windows x64 with Python 3.11 or later, Microsoft Edge, Windows PowerShell and the .NET Framework C# compiler.

## Keeping Windows, firmware and the web dashboard aligned

**Hard rule. Keep the Windows layout synchronized with the web dashboard.** Both use the same dashboard source. At the same window size, each page must have the same layout, visual hierarchy, controls, labels and status indicators. Check the same device states side by side before release. Smaller screens follow the shared responsive layout. Windows keeps its native window controls and offline guide.

Windows is the primary interface. It runs its own local dashboard and connects directly to the controller. The web dashboard remains a fully supported way to operate Solstice on a phone or computer. The controller owns equipment decisions, settings, protections and recording.

For every shared change, update the controller behavior and the two interfaces together. Use the same control names, units, limits, status messages and recovery behavior. Keep Windows features such as the offline guide in the app. Build that guide from the maintained user guide.

**Hard rule. Keep the user guide concise and current.** Update the steps, wiring and troubleshooting that change with the product. Use the names on the screen and explain how to check the result. Cut repetition. Keep design decisions, test evidence and release notes in separate documents. Verify the links and offline guide before release.

Before publishing, test the same working, unavailable and recovered device states in Windows and in the web dashboard at desktop and phone sizes. Compare both with the controller’s actual response. Verify the installed firmware version, served dashboard and Windows build separately. Distinguish simulated tests from equipment observations.

Push reviewed changes to GitHub as checks pass. Publish the matching Windows installer, portable ZIP and checksums with the release notes. Keep private settings, credentials, device identities, field logs and provisioned firmware out of the public checkout.

## Dashboard and desktop

```powershell
python -m pip install markdown-it-py==4.0.0 playwright
python -B Tools/assemble_dashboard.py --check
python -B Tests/test_dashboard_assembly.py DashboardAssemblyTests.test_packaged_preview
python -B "Windows App/build_guide.py" "$env:TEMP\Solstice-guide.html"
& ".\Windows App\Build.ps1" -Revision 15
```

The build downloads the pinned Inno Setup and WebView2 SDK packages, checks their hashes and produces the installer, ZIP and file hashes in `Windows App/Releases`. Use a new revision when building again. The installed application requires the Edge WebView2 Runtime.

- Edit [dashboard modules](Firmware/Dashboard/Dashboard%20Source), then run `python -B Tools/assemble_dashboard.py` to regenerate the local preview. Check the result before building Windows.
- Edit [USER_GUIDE.md](Firmware/Documents/USER_GUIDE.md) to update the manual. The Windows build checks the whole rendered text and its internal links.
- To verify downloads, run `Get-FileHash -Algorithm SHA256 .\Solstice-Windows-x64-4.3.1.15.zip` and compare the result with the matching line in **SHA256SUMS.txt**.

## Controller source

This release is for developers and people with an existing Solstice controller. The Windows installer does not program a bare ESP32. The controller image and signed dashboard depend on site-specific keys and provisioning.

1. Check the [board and wiring](Firmware/Documents/USER_GUIDE.md#wiring). Review [PinMap.h](Firmware/PinMap.h), your transfer hardware and the [partition table](ESP32%20Flash%20Layout/partitions.csv). The example assignments can differ from the board defaults. Check each one against the installed equipment.
2. Review the [firmware build script](Tools/build_solstice.ps1). It targets Arduino ESP32-S3 3.3.8 with 16 MB flash and OPI PSRAM, stages the NeoPixel library and uses pinned ESP-IDF and NimBLE source archives for the Bluetooth component. It advances the firmware version and creates a retained release. Use a dedicated build workspace.
3. Keep the management and dashboard signing identities specific to your installation. Preserve them for subsequent updates. The source contains staging markers. The build inserts the verification keys. Never distribute your private key store, card contents or settings backups.
4. The default Wi-Fi profile is empty. Begin on a trusted wired network. The optional JBD heater requires a separately verified matching hardware profile in an untracked `Firmware/LocalHeaterProfile.h`. This file defines the constant `VERIFIED_JBD_HARDWARE_ID` for the specific validated SP04S060 profile. Leave the file absent on unverified hardware. A reported model or address alone cannot establish compatibility with heater commands.
5. Perform the equipment and installation checks in the [guide](Firmware/Documents/USER_GUIDE.md#installation-checks). The examples and preview cannot verify physical contact positions, voltage, wiring or protective devices.

The source release excludes private commissioning captures, card images, local tool caches and identity stores. Some historical integration tests require these private datasets. The release checks cover dashboard assembly, packaging, public defaults, device configuration, management tools and offline Windows Help. No generic flash image is included.
