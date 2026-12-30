# Solstice user guide

## First installation

Solstice controls camper electrical equipment from a Windows app or a browser. Start with the controller and one computer. Add the battery monitor before configuring automatic charging. Connect and check each remaining device separately.

### Before you start

- Use a Waveshare **ESP32-S3-POE-ETH-8DI-8RO** with Solstice firmware installed. A bare development board needs programming before you can use this guide.
- Have the controller's microSD card, antenna, a suitable power supply, an Ethernet cable and access to the local router or switch.
- Collect the battery manufacturer's charging limits, the ratings of each charger, meter and shunt, and the connection details for each device. Label the wires at both ends.
- Disconnect power before making connections. Keep the AC sources and controlled loads isolated while assigning terminals. A qualified installer should wire and test the mains circuits, contactors and circuit protection. An on-screen Off indication cannot verify isolation.

### Start the controller

1. With the controller unpowered, fit the prepared microSD card in the TF slot and attach the antenna to **ANT**. Keep an existing controller's settings card with that controller.
2. Connect **ETH** to the local network. For a wired installation, connect the computer to the same router by Ethernet or Wi-Fi.
3. Connect the protected DC supply to the **7–36 V** terminal block, matching **+** and **−** on the case. A PoE-equipped board can instead use a compatible Power over Ethernet source.
4. Apply power. Check the **PWR** indicator and the Ethernet link. Find the controller in the router's connected-device list or use its assigned static address.
5. [Connect Windows](#solstice-for-windows). Confirm that the controller responds. Open **Settings → Recording** and check storage in **History → Browse → Logging and export**.

### Set up the equipment

| Order | Action | Check before continuing |
| --- | --- | --- |
| 1 | [Add the battery monitor](#devices-and-connections) and complete [Battery setup](#battery-setup). | The voltage, charge level and temperature belong to the correct bank. |
| 2 | Assign [meters](#meters-and-measurement-sources) and [sensors](#rs-485-and-modbus-rtu). | Each device reports on the intended circuit or in the correct location. |
| 3 | Set [input and relay assignments](#wiring). | The input numbers match the actual equipment and the inactive states are correct. |
| 4 | Configure the [inverter](#inverter), [transfer switch](#transfer-switch-and-ac-charger) and chargers. | The source, contact position and camper output agree. |
| 5 | Set [charging limits](#charging-policy) and choose the [operating mode](#operating-modes). | Check each device's Auto selection and the result at the equipment. |
| 6 | Complete the [installation checks](#installation-checks). | New readings appear in History at the saved interval. |

[Browse all topics](#contents)

## Contents

### Setup

1. [Solstice for Windows](#solstice-for-windows)
2. [Network setup](#network-setup)
3. [Devices and connections](#devices-and-connections)
4. [Meters and measurement sources](#meters-and-measurement-sources)

### Wiring and communications

5. [Wiring and polarity](#wiring)
6. [Board inputs and outputs](#board-io-and-status)
7. [AC power and feedback](#ac-power-and-feedback)
8. [DC power and meters](#dc-power-and-meters)
9. [Ethernet and Modbus TCP](#ethernet-and-modbus-tcp)
10. [RS-485 and Modbus RTU](#rs-485-and-modbus-rtu)
11. [Bluetooth and USB](#bluetooth-and-usb)

### Equipment operation

12. [Operating modes](#operating-modes)
13. [Transfer switch and AC charger](#transfer-switch-and-ac-charger)
14. [Inverter](#inverter)
15. [Solar controllers](#solar-controllers)
16. [Vehicle charger and generator](#vehicle-charger-and-generator)
17. [Cabinet fan, furnace and sensors](#cabinet-and-inside-sensors)
18. [Manual relay control](#inputs-and-outputs)
19. [Equipment fault resets](#equipment-fault-resets)

### Battery

20. [Battery setup](#battery-setup)
21. [Battery groups](#battery-groups)
22. [Charging policy](#charging-policy)
23. [Battery heater](#battery-heater)

### Records and maintenance

24. [History and daily totals](#history-and-daily-totals)
25. [Solar history and trends](#solar-history-and-trends)
26. [Recording and export](#recording-and-export)
27. [Troubleshooting](#troubleshooting)
28. [Software updates](#software-updates)
29. [Installation checks](#installation-checks)

## Solstice for Windows

### Connect to a controller

1. Run **Solstice Setup** on the PC. Start **Solstice** from the Windows Start menu. Connect the computer to the controller's network or its private VPN.
2. Choose **File → Connect to controller** or press **Ctrl+L**.
3. In **Controller address**, enter the controller’s private HTTP address. For example, if its address is 192.168.50.2, enter **http://192.168.50.2/**. Select **Use address**.
4. Open **Help → Connection details**. Confirm the address and connection state before changing any settings.

The app starts with **http://solstice.local/** on a new PC. If your network cannot resolve this name, use the IP address from the router. The app remembers the selected address. To change controllers, finish any open edits and repeat the connection steps. Select **Cancel** to keep the existing connection.

### Open the dashboard in a browser

On the same network, open the controller's address in a browser. If local name lookup is available, use **http://solstice.local/**. For remote access, connect to the private VPN and use the controller's network address.

The Windows app and the browser dashboard use the same controller settings. You can close either one while the controller continues automatic operation and recording. [Temporary relay selections](#inputs-and-outputs) end when you leave Relays.

### Windows commands

| Command | Shortcut |
| --- | --- |
| Help → Solstice guide | F1 |
| Back or Forward | Alt+Left or Alt+Right |
| Refresh | F5 |
| Overview, Battery, Solar, History, Controls, Settings | Ctrl+1 through Ctrl+6 |
| Next or previous page | Ctrl+Tab or Ctrl+Shift+Tab |
| Zoom in, zoom out, actual size | Ctrl+Plus, Ctrl+Minus, Ctrl+0 |
| Full screen | F11 |
| Save daily readings as CSV | Ctrl+S |
| Print | Ctrl+P |

**Edit** provides Undo, Cut, Copy, Paste and Select all. Use **Tab** and **Shift+Tab** to move between controls. Press **Space** to operate a focused switch.

The guide opens offline. Enter a device name, setting or terminal number in **Search the guide**. Select a topic or press **Enter** for the first match. **Back** returns to the preceding topic. **Done** closes the guide.

## Network setup

Open **Settings → Network** to change the Wi-Fi network or see Solstice's current Wi-Fi and Ethernet addresses. Solstice retains the previous Wi-Fi profile while it tries a new one. If no connection is established within 45 seconds, it restores the previous network. An interrupted trial also recovers the previous profile after reboot. Saving an unchanged network keeps the current connection.

### Ethernet

For Ethernet, choose **Automatic** to receive an address from the router, or **Manual** to enter an address and subnet mask. Enter a gateway when the Ethernet router provides internet or routed VPN access. Leave the gateway blank for a direct equipment network. Keep Wi-Fi or the hotspot online during setup. If Ethernet fails to establish an address, Solstice restores its previous settings after 45 seconds.

Select **Save Ethernet**. Reconnect using the address that appears under **Ethernet**. Check **Ethernet devices** for equipment on the wired network.

### Join a Wi-Fi network

1. Open **Settings → Network → Wi-Fi**.
2. Enter the **Network name** and **Wi-Fi password**. Select **Save Wi-Fi**.
3. Under **Wi-Fi mode**, choose **Join another Wi-Fi network**. If prompted, select **Save and restart Solstice**.
4. Connect the computer or phone to the same network. Open the controller at its assigned address.

### Use the Solstice hotspot

1. Choose **Use Solstice hotspot** under **Wi-Fi mode**. Enter the hotspot name and password.
2. Leave **Wi-Fi channel** on **Auto** to let Solstice choose a channel, or select a channel from 1 to 11.
3. Save the mode. If a restart is requested, wait for the hotspot to appear.
4. Join the hotspot from the computer or phone and open **http://192.168.4.1/**.

While the hotspot is on, Solstice stops trying to join other Wi-Fi networks. Keep an Ethernet connection available if you need to reach the wired network during setup. If the new mode fails its startup check, Solstice restores the previous mode.

## Devices and connections

### Add a device

1. Open **Settings → Devices → Add device**.
2. Choose the model and connection. Enter the address or select the matching device. See [Ethernet](#ethernet-and-modbus-tcp), [RS-485](#rs-485-and-modbus-rtu) or [Bluetooth and USB](#bluetooth-and-usb).
3. For a meter, choose the circuit it measures. For a temperature sensor, choose its location. For wired equipment, select its [input and output terminals](#wiring).
4. Check the proposed name and save. Reopen the device and confirm its first reading or equipment feedback.

Each saved device has its own connection and assignment. A saved name is for display. The selected type determines how Solstice communicates. A meter or sensor assignment determines where its readings are used.

### Edit or replace equipment

Select the device under **Settings → Devices**. Edit the connection on its device page. When replacing equipment, enter the replacement's own address and identification. Save and reopen the page to verify the new connection.

**Settings** retains unsaved edits when moving between dashboard tabs in the same open page. Save in the relevant section to apply changes. Closing or reloading the page discards unsubmitted edits.

### When a device goes offline

For maintenance or setup, leave a disconnected charger in **Settings → Devices**. Solstice keeps its settings and history. When you restore power, check **Solar** for a fresh reading. Other chargers can keep working within their own limits.

**Partial solar** includes only reporting chargers. An offline charger may still produce power. Loss of the Line Power meter pauses AC charging. Loss of a required battery reading pauses automatic charging.

### Remove a device

Open the device and select **Remove device** at the bottom of the page. Review the name and choose **Remove** or **Keep device**. Removing equipment keeps its recorded History.

## Meters and measurement sources

In **Settings → Devices**, each meter lists its model below its saved name. Open the SmartShunt or PZEM-017 and choose **Measures** to assign a circuit. Use **Inverter DC input** on the SmartShunt for the cable between the battery and the inverter. For another meter choose its actual bank or branch. Leave the amp rating blank if unknown. Reverse the direction only when a known load or charge shows the opposite sign. The rating describes the meter and does not change its calibration or charger limits.

### Choose what a SmartShunt measures

In **Settings → Devices**, add or edit a SmartShunt. Use **Measures** to choose the battery bank, inverter DC input, camper DC loads, solar branch, AC charger DC output, DC-DC charger or **Other DC circuit**. Give the circuit a name such as Fridge or Water pump. Enter the rating shown on the shunt and select the direction that matches the installation. Each circuit keeps its own readings. Only a whole-bank monitor can supply the battery level. Changing an existing role leaves past readings intact.

### Select the AC monitor

On the **PZEM-016** device page, select **Line Power monitor** for the meter covering the camper AC appliances and charger. If you have more than one meter, check the selected device name on the Line Power page after saving.

### Check the battery measurement source

Open **Battery → Battery setup → Measurement source**. Choose the monitor that measures the complete bank. A branch shunt measures only the current passing through its own cable. See [Battery groups](#battery-groups).

## Wiring

For communications cables, see [Ethernet](#ethernet-and-modbus-tcp), [RS-485](#rs-485-and-modbus-rtu) and [USB](#bluetooth-and-usb).

### Identify the terminals

The controller has two green terminal banks. Read the markings on the cover from the side you are working on. The numbers run in opposite directions when viewed from opposite sides.

| Marking | Connection |
| --- | --- |
| 7–36 V + and − | DC supply input |
| ETH | Ethernet cable to the switch or router |
| A+, B−, PE | RS-485 data pair and protective earth terminal |
| COM, DGND, DI1–DI8 | Digital input common, digital ground and eight signal inputs |
| CH1–CH8 | Eight changeover relay contacts. CH1 appears as RO1 in Solstice, through CH8 as RO8. |

### Connect a digital input

A digital input reports an external condition. Use an isolated contact or a compatible low-voltage signal. **Never connect mains voltage to a DI terminal.** For the AC inputs, use the isolated contacts of the voltage detection relays to switch the low-voltage signals described below.

1. Identify the signal and return at the sensing device. Check its output type against the controller's input diagram. For a positive switched DC signal, connect the signal return to the input **COM** and the switched positive signal to the assigned **DI**.
2. A voltage-free contact needs a sensing circuit. For a positive switched input, the contact switches the compatible sensing supply's positive lead to the DI. The supply return connects to COM. Check the common used by the other inputs before sharing it.
3. In **Settings → Wiring → Digital inputs**, assign the terminal and polarity. Select **Save changes**.
4. Open **Controls → Terminals**. Check the input with the condition absent, then present. Only the intended input should change.

### Connect a relay output

Each relay has a common contact and two switched contacts. Use the contact diagram printed above that channel. The common is the moving contact. **NO** closes when the relay energizes. **NC** opens when it energizes.

- For a device with a voltage-free remote input, use the two remote terminals specified by the equipment manufacturer. Connect them through the common and normally open contacts if closing the circuit requests operation. Keep external voltage off a voltage-free input.
- For a powered control input, match the control supply and interface to the equipment. The relay switches the control circuit. It supplies no voltage of its own.
- Use the appropriate interface for a contactor, charger, motor or furnace. Keep high-current battery and inverter cables off the controller's terminal blocks.

Open **Settings → Wiring** or the wired device. Choose the terminal number marked on the controller. **None** leaves it unassigned. Assign each output once. Confirm the existing output is inactive before reassigning it. Use **Relay labels** for the names shown in Controls. Save and reopen Wiring to verify the assignments.

### Active high and active low

| Terminal and setting | On | Off |
| --- | --- | --- |
| Input (DI) · Active high | Voltage present | Voltage absent |
| Input (DI) · Active low | Voltage absent | Voltage present |
| Relay output (RO) · Active high | Relay energized | Relay released |
| Relay output (RO) · Active low | Relay released | Relay energized |

Polarity changes the meaning of On and Off. It cannot change which physical contact is normally open. Check the contact and the setting together before connecting a load.

## Board I/O and status

Use this table for the dual-contactor camper installation. Check **Settings → Wiring** for the assignments on your controller. A row places two terminals with the same number side by side. Each terminal works independently.

| Terminal | Digital input | Relay output |
| --- | --- | --- |
| 1 | Inverter AC available | Inverter remote |
| 2 | Line Power available | Inverter contactor |
| 3 | Camper AC present | Line Power contactor |
| 4 | Line Power contactor position | Camper DC |
| 5 | Inverter contactor position | Cabinet fan |
| 6 | Vehicle power available | Vehicle charger |
| 7 | Unassigned | Furnace heat request |
| 8 | Unassigned | AC charger |

Use Equipment for daily controls, Terminals to read inputs and outputs, and Relays for manual overrides. Select DI1 through DI8 on any of those views for the assigned equipment, input level and active state. Select the same indicator again to close it. Looking at an input leaves every output alone.

**Output on** and **Output off** report the terminal. **Commanded on** or **Commanded off** means that terminal feedback is unavailable. Check the device reading to confirm what the appliance did.

## AC power and feedback

The transfer switch connects the camper to either Line Power or the inverter. A **contactor** is the switch that carries power. A **voltage detection relay** tells Solstice whether AC voltage is present. The inverter can be running while Line Power still supplies the camper.

| Connection | Line Power | Inverter |
| --- | --- | --- |
| Voltage detection relay at the source | DI2 | DI1 |
| Contactor control | RO3 | RO2 |
| Contactor closed feedback | DI4 | DI5 |
| Voltage detection relay at the camper output | DI3 | DI3 |

### Connect the signals

- **Start the inverter.** Connect the inverter’s remote on/off input to **RO1**. Turning on the inverter leaves the choice of power source to the transfer switch.
- **Check each source.** Connect the low-voltage signal from the inverter’s voltage detection relay to **DI1** and the signal from the Line Power voltage detection relay to **DI2**. These tell Solstice which sources have AC voltage before the transfer switch.
- **Connect the selected source.** **RO2** controls the inverter contactor. **RO3** controls the Line Power contactor. Keep the mechanical interlock and the opposing normally closed auxiliary interlocks in these circuits.
- **Confirm which contactor closed.** Connect the normally open position contact on the Line Power contactor to **DI4** and the one on the inverter contactor to **DI5**.
- **Check power at the camper.** Connect the low-voltage signal from the voltage detection relay after the transfer switch to **DI3**. It tells Solstice whether AC reaches the camper from either source.
- **Measure the load.** The **PZEM-016** monitors the camper AC output. Its current transformer measures the load conductor serving the appliances and charger. Its data cable goes to [RS-485](#rs-485-and-modbus-rtu).
- **RO8** operates the AC charger's solid-state relay through its control input. Confirm the charger's supply comes from the intended protected circuit.

Use the installed panel drawing for conductor routing, neutral switching, bonding, protection and coil voltages. This table identifies the controller connections. See [Transfer switch and AC charger](#transfer-switch-and-ac-charger) for operation.

## DC power and meters

### Battery bank

The battery monitor communicates with Solstice over Bluetooth. If a **SmartShunt** measures the entire bank, connect its **BATTERY MINUS** side to battery negative. Connect the return paths of all loads and chargers to **SYSTEM MINUS**. Connect the supplied fused battery voltage lead to **Vbatt+** as shown in the shunt manual. A return connected directly to battery negative bypasses the measurement.

### Branch meters

| Circuit | Connection | Select under Measures |
| --- | --- | --- |
| Inverter supply | Dedicated shunt in the inverter's DC return | Inverter DC input |
| Camper DC distribution | DC meter with the matching external shunt in the branch | Camper DC loads |
| Charger output | Dedicated shunt on that charger's DC circuit | AC charger DC output or DC-DC charger |
| Individual load | Meter on that branch only | Other DC circuit |

The PZEM-017 needs the shunt range to match the installed shunt. Connect its sense leads according to the meter and shunt markings. A meter assigned to one branch cannot supply a whole-bank measurement.

### Control circuits

**RO4** controls the camper DC distribution interface. **RO5** operates the cabinet fan interface. **RO6** enables the vehicle charger and **DI6** reports vehicle power. **RO7** requests furnace heat. Check whether the thermostat requires an isolated contact before connecting its interface. Battery heating uses the battery's own electronics.

## Ethernet and Modbus TCP

Connect the router, Solstice and the Ethernet equipment to the same network switch. Each Ethernet device needs a unique IP address. For a static address, check the subnet and reserve the address outside the range assigned to other devices.

### Morningstar chargers

1. Connect **TriStar** directly to the Ethernet switch.
2. For **ProStar**, connect the **EMC-1** to the charger's **MeterBus** port using the MeterBus cable. Connect the EMC-1 Ethernet port to the switch. Set the charger's MeterBus port for Modbus according to its manual.
3. Open **Settings → Devices → Add device**. Choose the charger model and **Ethernet**. For ProStar, enter the EMC-1 address. Enter the Modbus TCP port and the charger's unit number.
4. Save one charger at a time. Open **Solar** and select its name. Confirm that the battery voltage and charging stage update.

### Example address plan

| Device | Address | Connection |
| --- | --- | --- |
| Router on the equipment network | 192.168.50.1 | Gateway |
| Solstice | 192.168.50.2 | Windows and dashboard |
| TriStar | 192.168.50.4 | TCP 502, unit 1 |
| ProStar through EMC-1 | 192.168.50.5 | TCP 502, unit 1 |

In this example, the subnet mask is **255.255.255.0**. Both chargers can use unit 1 because they have different IP addresses. Unit 10 addresses the EMC-1 itself. Other installations may use different addresses.

## RS-485 and Modbus RTU

### Connect the bus

1. Identify the **A+** and **B−** terminals on Solstice. Run a twisted pair along the bus, continuing the same pair from device to device. Match the signal polarity printed in each device manual. Some manufacturers reverse the A and B names.
2. Provide each meter and sensor with its specified power supply. The data pair carries the Modbus messages. **PE** is protective earth.
3. Where termination is required, fit it at the two ends of the cable. The controller has a **120R** termination jumper. Enable it only if Solstice is at a terminated end and that end has no other terminator.
4. Assign a different Modbus unit number to every device on the cable. Program a new device separately if it shares an address with an existing one.

### Configure the meters and sensors

| Unit in this layout | Model or purpose | Serial format |
| --- | --- | --- |
| 1 | PZEM-016 AC power monitor | 9600, 8N1 |
| 2 | PZEM-017 camper DC meter | 9600, 8N2 |
| 3 | Cabinet temperature and humidity | 9600, 8N1 |
| 4 | Inside temperature and humidity | 9600, 8N1 |

The table is an address plan. Add only equipment that is fitted. Both formats use 8 data bits and no parity. The last digit is the number of stop bits. Solstice uses the format for the selected model.

Open **Settings → Devices**. Choose the device, select RS-485 and enter the unit number already programmed into it. Choose its measurement or sensor location and save. Check that all devices on the bus still update after each addition. Changing the address in Solstice only changes where it listens.

## Bluetooth and USB

### Battery monitor

For JBD monitoring, enter the Bluetooth address. For supported controls, also enter the hardware ID and software revision reported by that battery. These are distinct from a Victron pairing PIN. A replacement needs its own identification. Do not copy identification from another battery.

Open the device after saving. Confirm the battery model, charge level, cell voltages and temperatures. Check the actual battery identity before operating its switches.

### Victron SmartSolar and SmartShunt

1. In the device's VictronConnect settings, obtain the Bluetooth address and the 32-character Instant Readout key. Use the values for that individual device.
2. In **Settings → Devices**, add the corresponding model and choose Bluetooth. Enter the address and key. For a shunt, also select **Measures**.
3. For SmartSolar control, enter its six-digit pairing PIN and controller serial. Close any other active connection to the charger.
4. Save. Confirm that the measurements update and that the charger reports its control state. Detection alone cannot verify the key.

A saved-key indicator lets you confirm that a key exists. Leave a saved password field empty to keep the existing value.

### USB connections

For a supported SmartSolar **VE.Direct USB** connection, select the cable by its serial number. **UMC-1 USB** is an alternative ProStar connection. Check the selected adapter identity after replacing a cable.

For remote access through a phone, the iPhone USB tether connects to the router. When phone status is available, open **Settings → Network → iPhone** for charging, battery and connection details.

## Operating modes

Open **Controls → Equipment**. Use **Mode** to choose **Active mode** or **Storage mode**. The same switch appears in **Overview → Quick controls**. Wait for the selected mode to appear before leaving the page.

| Function in Auto | Active | Storage |
| --- | --- | --- |
| Camper DC Loads | Supplies DC loads, subject to low-battery protection | Switches the DC load output off |
| Camper AC Loads | Prefers Line Power. Can start the inverter if Line Power fails. | Uses Line Power when available. Leaves the inverter off if Line Power fails. |
| Charging | Uses the active charge target and can support measured loads | Starts at the lower storage level and stops at the upper level |
| Battery heater | Follows the heater settings and any preheat request | Follows the heater settings and any permitted storage charge request |

### Put the camper into service

1. Choose **Active mode**.
2. On **Camper DC Loads**, turn **Auto** on. Check the output indication.
3. On **Inverter**, turn **Auto** on if the inverter should start during a Line Power outage.
4. On **Camper AC Loads**, choose **Auto**. Verify the confirmed supply and camper AC.
5. Check **Allow charging** for each solar controller and the Auto setting on the other chargers you intend to use.

### Put the camper into storage

1. Open **Battery → Battery setup → Storage charging**. Enter **Start charging at (%)** and **Stop charging at (%)**. Set the stop level above the start level and save.
2. Check which loads need to remain powered. Selecting Storage releases ordinary manual requests for Camper DC Loads and inverter power. It returns a manually selected inverter supply to automatic transfer on a dual-contactor system.
3. Choose **Storage mode**. Check which outlets and DC loads have power. Verify the two charge percentages you saved.
4. Check each charger and the heater. A charger you turned off stays off in Storage.

At or below the lower level, Solstice requests charging. At or above the upper level, it stops the normal request. Between the two levels, it keeps the current decision. A balance charge can temporarily request a full charge. Storage charging requires a compatible battery profile and a current charge-level reading.

### Use Auto on one device

**Auto** on an equipment card gives Solstice control of that device. Its power switch follows the equipment state. To operate it yourself, turn **Auto** off on that card and use **Power** or **Manual On**. Confirm the resulting output. To restore automatic operation, turn **Auto** on again. Solstice reevaluates the device immediately.

For **Camper DC Loads**, set **Turn DC loads off below (%)** and **Restore DC loads above (%)** under **Battery → Battery setup → DC load protection**. In Active, automatic protection can shed the DC loads when the battery is low and usable charging is unavailable. The higher restore level prevents repeated switching.

Equipment controls retain their operating limits. The eight [Manual relay controls](#inputs-and-outputs) operate individual terminals directly.

## Transfer switch and AC charger

### Select the supply

1. Open **Controls → Equipment → Camper AC Loads**.
2. For automatic changeover, turn **Auto** on. Solstice gives Line Power priority.
3. For manual selection, turn **Auto** off. The confirmed source stays connected. Turn on **Line Power** or **Inverter** to change supplies. Turn the selected source off to disconnect the camper loads.
4. Open **Transfer switch** and check the requested supply, the contact positions and **Camper AC**. A pending request can appear while the inverter starts.

On a dual-contactor system, choosing **Inverter** requests a start even if inverter AC is absent. Solstice keeps healthy Line Power connected while waiting for five continuous seconds of inverter AC indication. It then checks release and separation before requesting the inverter contactor. A new inverter Off command cancels startup. The indicator senses AC presence and cannot measure voltage stability.

**Off** cancels the transfer request. The inverter remote has its own control. Solstice remembers saved Off and Auto selections after restart. If a save fails, check the selection again after restarting.

### Configure Line Power

1. Select **Line Power** on Overview. Choose the actual connection rating of **15, 20, 30 or 50 A**.
2. In **Settings → Devices**, select the **AC Power Monitor** that measures the appliances and charger together.
3. Open the AC charger under **Settings → Devices → Power**. Enter the maximum AC input current for your unit under **Full AC draw (A)**. For the **VEVOR 65**, enter **65** under **DC output (A)**. Use the ratings of the charger actually connected.
4. Set the current reserve and restart delay. Save and reopen the charger. Verify the supply limit, current and relay state under **Operation**.

### Operate the AC charger

- **Auto** follows the battery's charge request while Line Power is confirmed. Appliances have priority.
- **Manual On** saves a charging request. The charger can start later when the supply, current and battery conditions permit.
- To keep the charger off, turn **Auto** off and clear **Manual On**.

The AC charger stays off when the inverter supplies the camper.

| Charger status | What to do |
| --- | --- |
| **Paused for appliances** | The camper is using the available power. Turn off a load or let it finish. |
| **Checking AC current** | Watch the countdown. It restarts if the full charger draw and reserve no longer fit. |
| **Checking charger current** | Solstice checks the battery between starts. If the message persists, check the battery readings and charger output setting. |

With a 15 A supply and a 1 A reserve, the charger and appliances can use 14 A together. Check the circuit’s continuous load rating separately. Solstice responds after the meter detects a change. A breaker can still trip.

## Inverter

### Configure the remote

Open **Settings → Devices → Inverter**. Choose **Power switch** on the inverter page. Use **On/off switch** for a maintained remote or **Push button** for a timed pulse. Set the startup limit for the installed inverter. **Auto** gives Solstice control of inverter power.

Under **Battery protection**, set **Turn inverter off below (%)** and **Allow inverter restart at (%)** for the battery bank. Keep the restart percentage above the cutoff. Check the saved remote type before operating the inverter.

### Start and stop the inverter

1. Open **Controls → Equipment → Inverter**. To operate the remote manually, turn **Auto** off.
2. Turn **Power** on and check the inverter AC indication. To feed the camper from the inverter, select it in [Camper AC Loads](#transfer-switch-and-ac-charger).
3. Before stopping the inverter, select another available supply or turn Camper AC Loads off. Turn inverter **Power** off and check the inverter AC input.
4. Turn **Auto** on to restore automatic operation.

### Renogy PUH monitoring

Use **Generic** for a wired remote without model-specific monitoring. For a **Renogy PUH** (1000, 2000 or 3000 W), open **Settings → Devices → Inverter**. Under **Connection**, set **Model** to **Renogy PUH**. Open **Bluetooth**, choose the matching nearby address and save. **None nearby** means Solstice has no matching recent broadcast to list. You can also choose **Enter address…** if you know the inverter’s Bluetooth address. The wired remote still switches power. Solstice checks the inverter model before showing Bluetooth readings. If the phone app is connected, disconnect it so Solstice can connect.

## Solar controllers

### Enable or pause a charger

1. Open **Controls → Equipment → Solar chargers**. Select the controller by its saved name.
2. Turn **Allow charging** off to request a stop. Keep the device connected until the controller confirms the state. **Off requested** means confirmation is pending.
3. Turn **Allow charging** on to return the charger to automatic operation. Check its reported state and charging stage under **Solar**.

| Indication | Meaning |
| --- | --- |
| Enabled | The solar controller allows charging. Available light and battery conditions determine output. |
| Disabled | The charger reports a stop. Check the individual switch and operating mode. |
| Unconfirmed | Solstice can’t tell whether charging is enabled. Check the connection. |
| Night or Idle | The controller is communicating and may have no usable solar input. |

### Set charging voltages

Open **Solar** and select a controller. Check the battery profile and charger model before making changes. Use **Save** beside the value you want to change. Solstice checks the model, compares the previous setting and reads back the saved value. Automatic operation leaves the stored charger profile in place.

A Morningstar controller may request a restart after a change. For SmartSolar with a rotary preset, stop charging and select **Enable voltage editing**. Wait for the editable profile to be verified. If the change fails, check the recovery status before trying again.

### Use more than one charger

Solstice uses the solar current being delivered. A switched AC or vehicle charger needs room for its configured full output. The controller checks the battery between starts. In Active mode, available solar can support measured camper DC and inverter loads. Internal battery heating is excluded from this load calculation.

## Vehicle charger and generator

### Vehicle charger

1. In **Settings → Devices → Power**, open the vehicle charger. Assign **Vehicle power** to the engine or vehicle power signal and the charger enable to the matching relay.
2. Enter the charger's maximum DC output under **Battery → Charging limits**. Save.
3. Select **Auto** on the charger. With vehicle power available, check the input under **Controls → Terminals** and the charger enable output. The relay state confirms the enable signal. A separate output meter can confirm current.

On a vehicle charger with **Manual On**, turn Auto off to request a specific state. Return it to Auto after testing. A manual equipment request still requires vehicle power and battery permission.

### Generator

Add a generator only when a compatible control interface is installed. Set the control output, running feedback if fitted, charge targets and timing on its device page. Check the input at rest before enabling automatic starts.

- **Start** runs the configured start sequence. Check the running feedback.
- **Stop** runs the stop sequence. Check the stopped indication.
- **Auto** lets Solstice start and stop the generator using its saved conditions. Turning Auto off cancels automatic demand. Use **Stop** to shut down a running generator.

If **Waiting for setup** appears, check the generator configuration, output assignment and running feedback. See [Equipment fault resets](#equipment-fault-resets) for a failed sequence.

## Cabinet and inside sensors

In **Settings → Devices → Climate**, open **Furnace** for the thermostat, target and furnace output. This row is available even when the output is unassigned. **Cabinet fan** opens the fan settings.

### Add a temperature sensor

In **Settings → Devices → Temperature sensors**, open **Cabinet temperature** for the fan or **Inside temperature** for the furnace. Select **Senzooe XY-MD02** or **JRTH424** to match the actual instrument. Check **Temperature for**, select its programmed address and save. Choose **Add sensor** for an empty location. Verify a temperature and humidity reading after saving.

Check the [RS-485 address plan](#rs-485-and-modbus-rtu) before connecting a second sensor.

### Cabinet fan

**Cabinet fan** follows only its assigned air sensor. Choose its on and off temperatures on that device page. It starts at the higher setting and stops at the lower setting after at least two minutes of confirmed output. Between the two temperatures it holds its state. A missing reading cannot start cooling. If a reading is lost during a run, cooling continues until a fresh cool reading arrives. Removing or disabling the sensor releases the request. The displayed output describes the relay. It does not measure fan rotation. Set **Turn fan on at** above **Turn fan off at**. Allow at least 1.1 °C between the settings.

### Furnace and thermostat

1. Assign the **Inside temperature** sensor to the thermostat. Confirm the inside reading and the assigned furnace output.
2. Open **Thermostat**. Choose normal heating or freeze protection, then set the target. Normal heating accepts 10–30 °C. Freeze protection accepts 3–10 °C. Both use half-degree steps.
3. Check the heat request. The flame shows demand at the thermostat. Confirm burner operation at the furnace.
4. Choose **Off** to end thermostat demand. Confirm that the heat request clears.

## Inputs and outputs

### Check a terminal

Open **Controls → Terminals**. Select the input number and check the assigned function, signal level and active state. Compare it with the [board assignments](#board-io-and-status).

### Test one relay

Under **Controls → Relays**, RO1 through RO8 each have an **Output** switch and an **Auto** switch. [Manual control](Engineering/MANUAL_MODE.md#who-decides) is for supervised testing. Use the equipment card for normal operation.

**Warning.** With Auto off on a relay, that switch directly controls the selected output. The warning on the row summarizes automatic interlocks. It cannot block a manual command. Never request one contactor while the opposing contactor is closed. Keep the AC charger off when the inverter is supplying the camper.

1. Match the relay number and label to the wire. Check the current output and any separate equipment feedback.
2. Turn **Auto** off on that row. The current output is held.
3. Set **Output** to the required state. That switch changes only its own relay. Compare the command, actual output and equipment feedback.
4. Turn **Auto** on again. Verify that the equipment returns to its expected automatic state.

Leaving Relays, closing the view or restarting ends temporary control. If the connection drops, Solstice releases the temporary selection 12 seconds after the last check-in. Automatic changeover pauses while either contactor is in Manual.

## Equipment fault resets

A fault that stays on after its cause clears has a reset beside the affected equipment in **Controls**. Read the cause before resetting. If reset is unavailable, check the condition shown beside it.

### Transfer switch

**Pickup not confirmed** means the expected contact position and camper AC were not both detected in time. Check the source and [feedback assignments](#ac-power-and-feedback). A sustained overload can disconnect Line Power even with the charger off. Check the load and the transfer status. After the contacts and camper AC are confirmed off, use **Reset transfer** beside the switch in Quick controls or Controls. Reset leaves power off. Select your supply or Auto separately.

### Battery

Use **Reset battery protection** beside the charge and discharge switches after the battery reports fresh, safe readings and the protection flags clear. The reset acknowledges the Solstice fault. Use the battery controls separately if a switch needs to change.

### Generator

A configured Generator shows **Reset generator fault** beside its controls when a sequence fault is present. Correct the displayed cause first. Reset requires fresh stopped feedback and an inactive assigned output, preserves restart timing and leaves Generator Auto off. Reset does not start the generator.

## Battery setup

### Connect the battery monitor

1. Add the monitor in [Settings → Devices](#devices-and-connections). For a Bluetooth battery management system (BMS), match its address to the label or the manufacturer's app.
2. Open **Battery → Battery setup**. Under **Measurement source**, choose the monitor for the whole bank. **Voltage only** cannot provide a charge percentage.
3. Enter the rated capacity of the complete bank in amp-hours (Ah). Check the bank capacity with the battery manufacturer if the batteries are connected in series and parallel.
4. Select the battery chemistry. Enter the manufacturer's settings for the whole bank. Leave unknown optional profile values blank.
5. Save. Check the bank voltage, charge level and probe temperatures against the monitor. Correct a missing or implausible reading before relying on automatic charging.

Selecting a chemistry leaves the charger settings and battery protection limits unchanged. Automatic storage charging and balance charging use the LiFePO4 profile.

### Set full-charge detection

Enter the full-charge voltage, taper current and detection interval specified for the bank. Solstice records a full charge when the voltage reaches the threshold and charging current falls to the taper setting for the entire interval. A missing reading restarts the interval. Reaching a lower daily charge target ends normal charging without recording a full charge.

### Battery switches

If the BMS supports switching, open **Controls → Equipment → Battery**. Check the battery name and protection messages first. **Charge** controls current into the battery. **Discharge** controls current out. Switching discharge off can cut power to the controller and disconnect the app. Arrange a way to restore power at the battery before changing it.

After a change, check the switch state reported by the BMS. If it reports protection, correct the cause shown on **Battery** before [resetting protection](#equipment-fault-resets).

## Battery groups

### Add another battery

1. In **Settings → Devices**, add each JBD battery with its own Bluetooth address. Use a name that matches its physical label.
2. Open each battery and check its model and revision. Compare the voltage, cells and temperatures with the correct battery.
3. Keep the first battery assigned to the camper controls. If a separate monitor measures the combined bank current, select it under **Battery → Battery setup → Measurement source**.
4. Open each battery to check its switches and history. When the radio is reading another battery, check the age shown beside the last reading.

A pack monitor measures one battery. For parallel batteries, a whole-bank shunt must carry the combined current. See [DC power and meters](#dc-power-and-meters).

## Charging policy

### Set the limits

1. Open **Battery → Charging limits**. Under **Battery charge voltages**, enter the approved bank voltages for the selected profile. Use the temperature coefficient for the whole bank in millivolts per degree Celsius at 25 °C. Zero disables adjustment. A nonzero setting requires a battery temperature reading.
2. Under **Charge current**, set the maximum permitted battery current. Enter the output current of each switched charger at its configured power setting. Use the charger's DC output rating here. The AC input rating belongs on the [AC charger page](#transfer-switch-and-ac-charger).
3. Choose **Cell profile** and save the limits. Reopen the page and verify the values. Adjust an individual charger's stored voltages on its own device page.

The lower current limit wins. For example, if you set 100 A and the battery allows 60 A at its current temperature and charge level, Solstice uses 60 A. A 30 A charger can start only if at least 30 A is available. The charger keeps its own settings.

### Choose a cell profile

Use **EVE LF230** for the matching cells. For **Custom**, enter the two charge-level boundaries, the end temperature and the three charge rates for each temperature step. Use the manufacturer's table. A rate of 1 C means a current in amps equal to the rated capacity in amp-hours.

A step marked **≥** includes the boundary. A step marked **→** begins just above it. A zero rate, a temperature outside the table or 100% charge stops charging. Save the whole table together. Changing profiles preserves the custom values.

### Set up cell balancing

Open **Battery → Battery setup → Cell balancing**. The spread is the difference between the highest and lowest cell voltages.

- **Start spread (mV)** sets the difference that must persist before Solstice requests a full charge.
- **Completion spread (mV)** sets the smaller difference required to finish.
- **Delay (seconds)** is the time each condition must hold.

Completion also requires a 100% charge reading and fresh cell measurements. These controls set when Solstice requests a full charge. The BMS manages its own balancing circuitry.

## Battery heater

The JBD heater needs a matching hardware profile verified by the installer. If no profile is installed, heater commands are unavailable.

### Set the temperatures

1. Identify the battery's temperature probes. Verify that P2 and P3 report the intended locations.
2. Open the battery heater settings and select **Enable battery heater control**. Set **Start when coldest reaches (°C)** and a higher **Coldest probe target (°C)**.
3. Enter **Warmest probe limit in Auto (°C)** and **Manual heater limit (°C)** within the battery and heater specifications.
4. To warm a cold battery when charging is requested, enable **Preheat for charging** and set **Charge preheat target (°C)**. Save the settings.

### Operate the heater

Open **Controls → Equipment → Battery heater**.

| Selection | What happens |
| --- | --- |
| Auto | The colder of P2 and P3 starts the cycle. Both must reach the target. Preheating can start a cycle sooner and raise its target. Any probe reaching the upper limit ends the request. |
| Manual On | Requests heat up to the manual temperature limit. Check the remaining time and heater feedback. |
| Off | Ends the heat request. An existing pulse can take a few seconds to expire. |

Check P2 and P3. With a 10 °C charging minimum and a 12 °C preheat target, charging can begin at 10 °C if the battery can accept the current. Heating can continue until both probes reach 12 °C. Return to **Auto** for unattended operation.

## History and daily totals

Open **History**. Choose **Energy**, **Battery** or **Trends** for a chart, or open **Browse** to find a particular device, event or export. The available charts depend on the equipment you have added.

### Find a day

1. Choose the period. **24H** shows the last day in more detail. **7D**, **30D**, **90D**, **Year** and **All** are useful for comparing days.
2. Under **Browse**, choose **Daily totals**. Select a date to view its readings.
3. To investigate a change, open **Events** for the same date. Check which equipment reported the event and when.
4. In Windows, choose **File → Save daily readings as CSV** to keep a copy.

### Check battery history

Open **Battery** in History to review the reported charge level and battery measurements. Use **Cell voltages** to compare individual cells, or **Battery heater** to check a heating cycle. A shaded interval on a switch chart means both states occurred in that interval. Use the recorded samples to find the transition.

## Solar history and trends

### Compare solar chargers

1. Open **History → Browse → Solar energy**. Choose a charger and period.
2. Select a day to see production, charging stages and any recorded faults. A dot identifies a day with a fault. Choose **Inspect recorded samples** to see the measurements.
3. Choose **Fit to screen** for the full period or **Actual spacing** for wider bars. **Expand chart** opens the full-screen view. Select **Done** to return.

Two vertical bars mark a day when charging was disabled throughout and production rounded to zero. Check the date and reason below the chart. **Start new solar period** starts a new total for all chargers and keeps earlier daily readings and lifetime counters.

### Compare measurements

1. Open **History → Trends**. Select **Primary** and choose a measurement.
2. Choose **Compare with**, select another measurement and use **Add comparison**. Choose **Show chart**.
3. Use **Inspect time** to read the values at a particular time. Under **Chart tools**, use **Zoom in**, **Zoom out** or **Full range**.
4. Select **Export CSV** to save the displayed data. **Clear comparisons** removes the extra series from the chart.

## Recording and export

### Choose how often to record

Open **Settings → Recording**. Set **Record every (seconds)** between 10 and 3600. A shorter interval uses more storage. **Keep free on the SD card (MiB)** sets the space to reserve. Select **Save changes**.

Open **History → Browse → Logging and export**. Choose **Refresh storage details**. After the saved interval, check that the time of the last saved reading advances. The controller can record with the Windows app and browser closed.

### Save a copy

Use **Export recorded telemetry** for detailed readings. Use **Export CSV** in Trends for a particular comparison. For a daily summary in Windows, use **File → Save daily readings as CSV**. Open the saved file and check its dates before clearing anything.

### Clear stored readings

**Clear History** is beside the History title. On a narrow screen it uses a trash icon. Cancel leaves the readings unchanged. Confirming permanently removes recorded graphs, daily readings and events. It keeps equipment, settings and lifetime counters. Export any records you need before clearing.

## Troubleshooting

### Windows cannot connect

1. Check the controller's power and Ethernet link. Confirm the PC is on the same network or connected to the private VPN.
2. In the router's device list, find the controller's current address. If using the Solstice hotspot, check that the PC is still connected to it.
3. Open **File → Connect to controller** and enter the address. Use **Help → Connection details** to verify the connection.
4. If the connection failed after a network change, try the last working address after the [network recovery period](#network-setup).

### A reading is missing or stops updating

Check the last reading and device power. If you switched the device off for maintenance, leave it configured. If several devices stop together, check their shared connection.

| Connection | What to check |
| --- | --- |
| Ethernet | Check the link lights, unique IP address, subnet, TCP port and unit number. For ProStar check both the MeterBus and Ethernet cables on the EMC-1. |
| RS-485 | Check the pair's polarity, power to each instrument, unit numbers and model selection. If adding one device interrupted the bus, check for a duplicate unit number. |
| Bluetooth | Match the address and device type. Check the Victron key or battery identification. Disconnect a phone app occupying the device. |
| USB | Check the adapter, cable and selected serial number. |

After reconnecting, watch the reading time advance. A fresh **0 W** means the meter sees no power. A dash means there is no current reading.

### Equipment does not start

| Symptom | First checks | Confirm the result |
| --- | --- | --- |
| Camper DC is off | Check Active or Storage, the DC Auto setting and battery protection. | The DC output and the equipment on that circuit both respond. |
| No AC at the outlets | In Camper AC Loads, check the source selection. Look for incoming AC, the selected contactor's feedback and camper AC in that order. | Only the selected contactor reports closed and camper AC is present. |
| Inverter runs but outlets are off | Check **Camper AC Loads** separately from the inverter remote. Look for a pending transfer or a fault. | The inverter supply is selected and confirmed. |
| AC charger is off | Open the [AC charger](#transfer-switch-and-ac-charger). Check its status, Line Power and battery temperature. | Confirm that the charger is delivering current. The relay alone only shows the switch position. |
| Solar charger is idle | Check **Allow charging**, the reported charging stage, battery limits and available solar input. | The charger reports its state. Check current when sunlight and battery demand are available. |
| Battery heater stays off | Check heater control, P2 and P3, the warmest probe and the selected targets. | Check heater feedback and probe temperatures during a heat request. |
| Fan or furnace has no temperature | Check the sensor address and **Temperature for**. The fan uses Cabinet and the thermostat uses Inside. | Both locations report the correct temperature. |

If the indicators disagree or both contactors show closed, stop using transfer controls and have the wiring checked. Never use a Manual relay to clear a fault. For a latched fault, follow [Equipment fault resets](#equipment-fault-resets).

### Settings or records are missing

- **A change disappeared.** Reopen the section, correct any highlighted field and save there. Check the confirmation and reopen the page. Confirm the controller address if the value still differs.
- **History has a gap.** Check the selected dates, controller time, free card space and last saved reading under [Logging and export](#recording-and-export). Compare the last saved time with the recording interval. Export available readings before servicing the card.
- **The problem returns.** Record the exact message, time, operating mode and affected device. Save the relevant readings and events so the installer can compare the command with the equipment response.

## Software updates

### Windows app

Close Solstice after saving any changes. Run **Solstice Setup** for the new version, then reopen Solstice. Check the controller address in **Help → Connection details**. Press **F1** for the guide included with the app.

### Browser dashboard

Open **Settings → Software Update**. In **Dashboard**, choose the signed `.solstice` file prepared for your current dashboard and press **Install dashboard**. Keep the page open until **Reload dashboard** appears. Reload when ready. A dashboard update keeps your settings and leaves the controller running. Cancel before the last part to keep the existing page. To retry, select the same file and press Install again.

### Controller firmware

1. Save any edits. Plan for the controller to restart. Allow for an interruption to controlled equipment.
2. Open **Settings → Software Update → Firmware**. Under **Firmware file**, select the matching Solstice firmware `.bin` file.
3. Choose **Install firmware**. Keep the update window open and leave the controller powered through restart.
4. Reconnect and check the running version. Verify the selected mode, source feedback, device readings and recording interval.

## Installation checks

Use this list after the first installation or when replacing equipment. Have the installer verify the AC circuits and interlocks before putting the transfer switch into service.

- **Controller.** The app reconnects at the saved address. The controller time and recording interval are correct.
- **Battery.** The selected monitor covers the intended bank. Voltage, charge level and temperatures agree with the battery monitor. Charging limits match the battery and chargers.
- **Meters and sensors.** Each reading updates. A known load changes the meter assigned to that circuit. Each temperature appears under the correct location.
- **Inputs and outputs.** The terminal numbers and polarity match the wiring. Solstice shows which contactor is closed and where the voltage detection relays sense AC.
- **AC supply.** The installer has checked Off and each fitted supply separately. The selected source, contact position and camper AC agree.
- **Chargers.** Each fitted charger reports the expected state. Verify charging current when the source is available and the battery calls for a charge.
- **Controls.** Return all supervised relay switches to Auto. Select the intended equipment settings and [Active or Storage](#operating-modes).
- **Records.** Confirm that new samples appear in History. Keep the equipment labels, wiring diagram and final settings with the camper.
