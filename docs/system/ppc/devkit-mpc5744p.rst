.. SPDX-License-Identifier: GPL-2.0-or-later

NXP DEVKIT-MPC5744P (``devkit-mpc5744p``)
=========================================

This page belongs to the e200 fork of QEMU and is not an upstream QEMU
document.

The ``devkit-mpc5744p`` machine is the NXP DEVKIT-MPC5744P board with
its MPC5744P (144 LQFP) as revision E1 of the board is wired. The wiring
comes from the board's schematic, SCH-29333 Rev. E1 of 23 May 2019
(``reference/DEVKIT-MPC5744P_RevE1_Schematic_SCH-29333.pdf``),
transcribed into ``plans/devkit-mpc5744p-nets.tsv``. The board model's
tables and the pin map below are generated from that file by
``plans/tools/devkit_nets.py``, so the model and this page say the same.

Rev. B, whose LIN, CAN, FlexRay and power circuits differ, has no
schematic among the reference documents; ``rev=B`` is refused rather than
guessed.

Starting it
-----------

::

  qemu-system-ppc -M devkit-mpc5744p -serial stdio -kernel firmware.elf

The default core is e200z4251n3, the DEVKIT's core; ``-cpu e200z446n3``
and ``-cpu e200z760n3`` run the same SoC with a core that also executes
Book E code and SPE, which no such chip has.

What the board wires where
--------------------------

``serial0``
  LINFlexD_0, PB2 TX and PB3 RX: the OpenSDA virtual COM port (sheet 8,
  U12 and U14).

``serial1``
  LINFlexD_1, PD9 TX and PD12 RX, through J175 to the LIN transceiver of
  the MC33FS6522 SBC (sheet 11), which echoes what it sends. Not
  connected without 12 V, or with J175 moved to the headers.

``canbus0``
  FlexCAN_0, PB0 TX and PB1 RX, through J174 to the SBC's CAN
  transceiver, under the same conditions.

``canbus1``, ``canbus2``
  CAN_1 and CAN_2, which have no transceiver on the board: a ``can-bus``
  there stands for one wired to their pins.

LED D7
  PC11 red, PC12 green, PC13 blue; cathodes through 270 ohm, common
  anode on 3V3_SR2: lit while the pad is low. QOM ``led-red``,
  ``led-green``, ``led-blue`` (read-only).

SW1, SW2
  PF12, PF13, to 3V3_SR2 while pressed, 10 kohm to ground. QOM ``sw1``,
  ``sw2``.

RV1
  5 kohm from VDD_AREF (3.3 V) to ground, wiper on PE12, ADC1_AN6. QOM
  ``potentiometer``, its travel, 0 to 4095.

The NXP examples for the board say that LINFlexD_1 on PD9 and PD12 is
the USB serial port. That is not true of Rev. E1, where it is LINFlexD_0;
the examples' comments are not a source for this model.

Supplies and jumpers
--------------------

``ext-12v=on|off``
  12 V at the barrel jack, which feeds the SBC and so its CAN and LIN
  transceivers. On by default.

``jumpers=J174=3-5+4-6,J29=fitted``
  Jumper positions other than the schematic's defaults. The jumpers are
  those of the netlist: J174 and J175 (MCU to the SBC, or to the headers),
  J176, J178 and J180 (MCU to the FlexRay transceivers, or to the
  headers), the level translator enables J21, J23, J25, J27, J29 (a shunt
  turns the translator off) and their supply selectors J20, J22, J24,
  J179, J28, the header supplies J31 and J39, J171, and the board supply
  selectors J43, J44 and J45.

J43, J44 and J45 are drawn on 1-2 with pin 1 on the USB regulators and
pin 3 on the SBC, while the note beside them says that 1-2 is the SBC.
Which supply the board uses by default is therefore unresolved; the model
keeps the drawing, and refuses J45 at 2-3 without 12 V, since the MCU
would have no supply.

Signals for a harness
---------------------

With ``sil=<chardev>`` a harness drives and watches the board's nets
(:doc:`e200-sil`): the connector pins below by name (``J1-2``), the nets
by label (``net:LED_RED``), the parts (``part:SW1``, ``part:RV1``,
``led:D7-red``), and the pads to watch (``pad:PC11``).

Fidelity limits
---------------

Beyond those of :doc:`e200-sil`:

- The SBC is its routes, its 12 V supply and the idle level of its
  receivers. Its watchdog, its SPI registers (PC4 to PC7), its fail-safe
  outputs and its CAN and LIN modes are not modelled; its data sheet is
  not among the reference documents.
- The FlexRay transceivers are routes only; FLEXRAY_0 is not modelled.
- The OpenSDA bridge always has its USB supply.
- The level translators' 5 V option (J20 and the others at 2-3) changes
  nothing in the model.

Unresolved
----------

- Rev. B of the board (no schematic).
- The default supply of J43 to J45 (the schematic disagrees with itself).
- Pins 3 and 4 of P111, which the schematic does not show legibly.
- Pads that the netlist does not place on any net (PB4, PB5, and every
  pad that the 144 LQFP does not bond out) are on no net of the model.

Connector pins
--------------

.. include:: devkit-mpc5744p-pins.rst.inc
