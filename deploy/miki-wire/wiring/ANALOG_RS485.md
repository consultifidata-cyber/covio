# Wiring: 4-20 mA sensors through the RS485 module (firmware 1.7.0)

Frozen 7 Dec 2026. First machine: Auto Profile, 4000 Ton Hydraulic Press.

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
| Module **CH1−, CH2−, CH3−** | module **V−** (pre-linked in the office)                      |

| Module input | Sensor                                                                    | Its two wires                                           |
| ------------ | ------------------------------------------------------------------------- | ------------------------------------------------------- |
| **CH1**      | Temperature: the Multispan PTC-1202A-M1's analogue output, set to 4-20 mA | AO+ → CH1+, AO− → CH1− (the controller drives the loop) |
| **CH2**      | Oil level, 2-wire 4-20 mA                                                 | + → 24 V, − → CH2+                                      |
| **CH3**      | Pressure, 2-wire 4-20 mA                                                  | + → 24 V, − → CH3+                                      |
| CH4          | spare                                                                     | —                                                       |

Not needed: the SLD terminal and a 120 Ω terminator, for a cable under 10 m
at 19200 baud. Use a twisted pair for A/B.

## Settings

- Module address switch: **00** (address 1, 19200 8-N-1). The firmware expects
  exactly this; nothing is set at the plant.
- Multispan controller, once, from its menu: analogue output type = 4-20 mA
  (parameter 67), retransmission low / high = the temperature range wanted
  (parameters 68 / 69, e.g. 0-200 °C).
- Each sensor's range (bar, %, °C at 4 mA and 20 mA) is typed into covio.in,
  never into the board.

## Buying sensors

Ask for **"2-wire, 4-20 mA, 24 V loop-powered"**. Not 0-10 V, not 3-wire.

## Office pre-wiring kit (so the plant visit is screw terminals only)

1. Module on a short DIN rail, CH1−/CH2−/CH3− linked to V−.
2. Red/black power pair and a twisted A/B pair, ferruled and labelled.
3. Label on the module: CH1 TEMP · CH2 OIL · CH3 PRESSURE.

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
  (check its + on 24 V and − on CHn+).
