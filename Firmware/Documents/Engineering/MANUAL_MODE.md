# Manual mode

**Solstice · Owner’s design specification · December 29, 2026**

**Controls → Relays**  ·  [Installed behavior](../USER_GUIDE.md#inputs-and-outputs)

**Eight switches. One per relay. On and Off use the [configured output polarity](../USER_GUIDE.md#active-high-and-active-low).**

**Unrestricted Manual is for supervised testing only.** It applies only to the eight output switches in **Controls → Relays**. It leaves the equipment controls, Camper AC Loads source selector, saved modes and wiring unchanged.

## Who decides

**Manual.** The operator directly commands each relay On or Off. The switch sets the output. Solstice does not decide whether to allow the command. The same rule applies to every assignment, including both contactor outputs and unassigned relays. Each switch is independent.

**Auto.** Solstice decides what to run from the current readings and saved settings. Its conditions, limits, timers, fault responses and software interlocks apply only in Auto for that relay. They cannot block, delay, reverse or cancel a Manual command. Other relays remain in their selected modes.

The operator can hold an output On with no automatic demand or Off while Auto calls for it. **Auto** on that row returns the decision to Solstice. Feedback reports the result. The switch does not wait for a reading before sending a command.

**Wiring.** On and Off have the same meaning in Manual and Auto. Interpret them at the assigned terminal. The board conversion is internal and must never require the operator to reverse a switch or compensate for the board.

**Which control is being used matters.** A request to select a supply in **Camper AC Loads** runs the transfer sequence. A request on a contactor row in **Controls → Relays** selects only that relay’s level. A charger setting controls charging policy. A Manual switch on the charger relay holds the selected output independently of that policy. Neither assignment changes what the switch means.

## What the operator sees

**Manual warnings requested December 29.** Show a small advisory on the same row before the operator energizes a relay in Manual. Summarize the Auto conditions that matter for the current assignment. For the Line Power contactor, say “Do not energize while the inverter contactor is closed.” For the inverter contactor, say “Do not energize while the Line Power contactor is closed.” Use actual contact feedback for any statement about the present position. Treat missing feedback as unknown. Do not infer position from an output command. Follow reassignment and leave an unassigned row free of stale warnings.

This text is informational only. It adds no confirmation, delay, interlock or change to command ownership. Keep the requested state, actual output and equipment feedback visible separately.

Keep **RO1 through RO8** in numerical order in one continuous list on phone and desktop. Each row shows the relay number, its current assignment, one standard Solstice output switch and a separate Auto switch. Align both controls in the same columns on every row. The Auto switch shows whether Auto owns the relay. Turning Auto off holds the current output level in Manual; the output switch then directly changes that relay. Turning Auto on releases only that row to Solstice. Changing an assignment changes the label without removing its controls. An unused output stays visible as **Unassigned**.

A tap acts immediately. No Save, confirmation step, page reload or wait for a graph. The switch follows the actual output reading. A tap alone cannot turn it green. Use the standard dash for unknown feedback. If the output differs from the command, show the actual state and a short reason on that row.

## What each action means

| Action | Expected result |
| --- | --- |
| Open Relays | Show the current outputs. Opening the page changes nothing. |
| On | The selected relay turns on and stays on across automatic updates. |
| Off | The selected relay turns off and stays off across automatic updates. |
| Auto on one row | Release that relay. Solstice decides the output from current conditions. |
| Leave or close Relays | Return the relays controlled by that page to Auto. Keep saved settings unchanged. |
| Lose the connection or restart | Return to Auto if the session is lost. No temporary command survives a restart or replays on reconnect. |

Use the same eight switches locally and over the private connection.

## What counts as success

The operator can tell **what they selected**, **what the output did** and **what the equipment did**. These can differ. A fan relay can be on with no fan connected. A charger can be enabled without delivering current. A contactor has a separate position reading, and camper AC has its own indication.

**Off and Auto are different.** Off holds the relay off. Auto hands it back. If Solstice still needs the output, the relay may be on after the handoff.
