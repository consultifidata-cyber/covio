# Wiring: 4-20 mA sensors through the RS485 module (firmware 1.7.0)

Frozen 7 Dec 2026. Full version for agents: Covio repo `docs/runbooks/analog-sensors-4-20ma.md`. First machine: Auto Profile, 4000 Ton Hydraulic Press.

Board: Waveshare ESP32-S3-POE-ETH-8DI-8DO. Module: veawe UIO-4IN-20mA
(4 x 0-20 mA in, Modbus RTU on RS485, 15-24 V DC, not isolated).

## The rule

**One 24 V DC supply feeds the board, the module and the sensors.** One shared
0 V is what lets RS485 work on two wires (A, B) with no ground wire.

## Wires

| From                        | To                                                            |
| --------------------------- | ------------------------------------------------------------- |
| 24 V supply +               | board 7-36 V **+**, module **V+**, each 2-wire sensor's **+** |
| 24 V supply − (0 V)         | board **−**, module **V−**                                    |
| Module **A**                | board RS485 **A**                                             |
| Module **B**                | board RS485 **B**                                             |
| Module **IN1−, IN2−, IN3−** | module **V−** (pre-linked in the office)                      |

| Module input | Sensor                                                                    | Its two wires                                           |
| ------------ | ------------------------------------------------------------------------- | ------------------------------------------------------- |
| **IN1**      | Temperature: the Multispan PTC-1202A-M1's analogue output, set to 4-20 mA | AO+ → IN1+, AO− → IN1− (the controller drives the loop) |
| **IN2**      | Oil level, 2-wire 4-20 mA                                                 | + → 24 V, − → IN2+                                      |
| **IN3**      | Pressure, 2-wire 4-20 mA                                                  | + → 24 V, − → IN3+                                      |
| IN4          | spare                                                                     | —                                                       |

The module's terminals are printed **IN1+ … IN4−**; veawe's datasheet calls
the same terminals CH1+ … CH4−. On covio.in they are CH1 … CH4. This 2-wire
hookup (24 V → sensor +, sensor − → INn+, INn− → 0 V) is the one in veawe's
own wiring diagram.

Not needed: the SLD terminal, for a cable under 10 m at 19200 baud. The
board's `NC`/`120R` jumper by its RS485 terminal can stay where it is. Use a
twisted pair for A/B.

## Settings

- Module **Modbus Address** dials (printed **10's** and **1's**): both at **0** = "00"
  (veawe default mode: address 1, 19200 8-N-1, whatever is stored). If one is
  moved by mistake: power off, both back to 0, power on. The firmware expects
  exactly this; nothing is set at the plant.
- Multispan controller, once, from its front-panel menu: **Analog Output Type**
  = 4-20 mA DC, **RT Low Range** / **RT High Range** = the temperature range
  wanted (e.g. 0 and 200 °C). (67 / 68 / 69 are these settings' register
  numbers in its Modbus sheet, not menu numbers.) Type the same two numbers on
  covio.in as the values at 4 mA and 20 mA.
- Not 0-20 mA on the controller: its low end would read as 0 mA, which
  covio.in shows as "Sensor wire broken".
- Each sensor's range (bar, %, °C at 4 mA and 20 mA) is typed into covio.in,
  never into the board.

## Buying sensors

Ask for **"2-wire, 4-20 mA, 24 V loop-powered"**. Not 0-10 V, not 3-wire.

## Office pre-wiring kit (so the plant visit is screw terminals only)

1. Module on a short DIN rail, IN1−/IN2−/IN3− linked to V−, both dials at 0.
2. Red/black power pair and a twisted A/B pair, ferruled and labelled.
3. Label on the module: IN1 TEMP · IN2 OIL · IN3 PRESSURE.

## Check on site

On the board's serial console (USB, 115200): type `ai`.

```
ai: address=1 asks=12 answers=12 timeouts=0 bad=0 exceptions=0
ai: CH1   9.840 mA  ok
ai: CH2  12.002 mA  ok
ai: CH3   4.010 mA  ok
ai: CH4   0.000 mA  wire_broken      <- spare, expected
ai: sending readings: yes
```

- `timeouts` climbing, `answers` 0: A and B swapped, no 24 V on the module,
  or the address switch is not 00.
- A channel `wire_broken` that should be live: the sensor's loop is open
  (check its + on 24 V and − on INn+).
- `exceptions` climbing: the module answered but refused the request; send
  the `ai` output to the office.

## Accuracy check (before leaving the plant)

1. **Right channel.** Unplug one sensor at a time: only its own line on
   `ai` (and its row on covio.in) may go to `wire_broken`.
2. **Temperature matches the controller.** The Sensors card on covio.in must
   show the controller's PV within about 1 °C. Check once with the AO− wire
   connected and once with it lifted: if the controller's own PV display
   moves when AO− is connected, its output shares ground with the
   thermocouple. Stop and call the office.
3. **Pressure and oil level** match the machine's own gauge (or the sensor
   at rest: 0 bar reads close to 4 mA).

Expected accuracy: the module is 0.1 % of 20 mA (about ±0.02 mA). Over
0–200 °C that is about ±0.25 °C, plus the controller's own output error.
