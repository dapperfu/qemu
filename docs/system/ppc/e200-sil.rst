.. SPDX-License-Identifier: GPL-2.0-or-later

e200 software-in-the-loop bridge (``devkit-mpc5744p``)
======================================================

This page belongs to the e200 fork of QEMU and is not an upstream QEMU
document.

The ``devkit-mpc5744p`` machine can give a test harness outside QEMU the
pins of the MPC5744P: the harness puts levels on the pads and millivolts
on the analog inputs, is told when a pad changes, and can step virtual
time. The firmware under test runs unchanged. It still has to configure a
pad as an input to see a level, and to start a conversion to see a
voltage.

The bridge is apart from QMP, which keeps managing the machine, and from
qtest, which is for testing the device models and not for use with a
running firmware.

Starting it
-----------

The bridge is on the chardev that the ``sil`` machine property names::

  qemu-system-ppc -M devkit-mpc5744p,sil=sil \
      -chardev socket,id=sil,path=/tmp/sil.sock,server=on,wait=off \
      -icount shift=4,sleep=off -S -display none -kernel firmware.elf

Any chardev will do; a Unix or a TCP socket is the usual one. One harness
is connected at a time. ``-icount`` makes virtual time a count of executed
instructions, which is what makes a run repeatable (see `Time`_), and
``-S`` keeps the firmware from starting before the harness is there.

Messages
--------

Each message is one JSON object on a line of its own, in both directions.
A line holds at most 65536 bytes.

Every request has:

``v``
  The version of the protocol, ``1``.

``seq``
  An integer from 0 up that grows with every request of a connection.

``op``
  What is asked for.

``session`` (optional)
  The session, as the bridge names it in its messages. A request for
  another session is refused.

``time_ns`` (optional, see the requests)
  The virtual time at which the request takes effect. Without it the
  request takes effect at once.

Every message of the bridge has ``v``, ``session``, a ``seq`` of its own
that counts the messages of the connection from 0, ``time_ns``, the
virtual time in nanoseconds at which it was sent, and ``event``. An
answer to a request also has ``reply_to``, the ``seq`` of that request.

A connection starts a session with a new name; ``seq`` starts again in
both directions. The bridge sends nothing until it is asked.

Every request is answered, by an ``ack`` or by an ``error``. Nothing is
dropped silently and nothing is reordered: requests take effect in the
order of their ``time_ns``, and those for the same time in the order they
were sent. Messages of the bridge for the same ``time_ns`` are in the
order of their ``seq``.

Requests
--------

``hello``
  Starts the conversation and chooses the time mode with ``time_mode``,
  ``"realtime"`` (the default) or ``"deterministic"``. The ``ack`` holds
  the capabilities.

``capabilities``
  The ``ack`` holds:

  ``protocol``, ``machine``
    ``"e200-sil"`` and the name of the machine.

  ``time_modes``, ``time_mode``, ``icount``
    The time modes, the one in use, and whether QEMU runs with
    ``-icount``.

  ``ops``, ``events``
    The requests and the events of this bridge.

  ``unsupported``
    Requests and events that belong to the protocol and that this bridge
    does not do. At present: ``uart_rx``, ``uart_tx``, ``can_rx``,
    ``can_tx``, ``pwm_edge``, ``interrupt`` and ``watchdog_reset``.

  ``pins``
    The pins: ``name``, the ``net`` the board has on it if any, the
    ``level`` now, and ``driven`` if the harness drives it.

  ``analog``
    The analog inputs: ``name``, ``net``, the ``bits`` of a result and the
    reference ``vref_mv``.

``read_gpio``
  The ``ack`` holds what the capabilities say of ``pin``: ``name``,
  ``net``, the ``level`` now, and ``driven`` if the harness drives it.

``drive_gpio``
  Puts ``level``, 0 or 1, on ``pin``; ``null`` lets go of the pin. The pin
  is named by its name or by its net. Takes ``time_ns``; the ``ack`` of a
  request for later has ``scheduled``.

  A level is put on the pad from outside, as a button or another chip
  would. If the firmware drives the pad, the pad keeps the firmware's
  level: the request is accepted, the ``ack`` has ``contention``, and the
  level of the harness shows once the firmware lets go. For a scheduled
  request the bridge sends a ``contention`` event at that time instead.

``drive_analog``
  Puts ``millivolts`` on the analog input ``pin``. A conversion that ends
  after that gives ``millivolts * 2^bits / vref_mv``, rounded down. Below
  0 mV it gives 0 and above the reference full scale, and the ``ack`` has
  ``clipped``. Takes ``time_ns``.

``advance_time``, ``run_until``
  Deterministic mode only: lets the machine run for ``delta_ns``, or
  until the virtual time ``until_ns``, and stops it again. The ``ack``
  comes when it has stopped. One of them runs at a time.

``reset``
  Resets the machine, as the reset button does. Takes ``time_ns``.

Events
------

``ack``
  The request ``reply_to`` was accepted.

``error``
  The request ``reply_to`` was refused and has had no effect. ``code`` is
  one of the codes below, ``message`` says more for a person to read, and
  ``rejected`` counts the refusals since QEMU started. ``reply_to`` is
  ``null`` if the line had no usable ``seq``.

  ============== ======================================================
  bad_json       the line is not a JSON object
  bad_request    a member is missing or has the wrong type or value
  bad_version    ``v`` is not a version of this bridge
  bad_seq        ``seq`` is not above the one before
  bad_session    ``session`` is not this session
  unknown_op     no such request
  unsupported    the request is known and not done by this bridge
  unknown_pin    no such pin or analog input
  late           ``time_ns`` or ``until_ns`` is in the past
  wrong_mode     time is stepped in deterministic mode only
  busy           the machine is running for ``advance_time`` already
  queue_full     too many requests wait for their time
  line_too_long  the line is longer than 65536 bytes
  ============== ======================================================

``gpio_changed``
  The ``level`` of ``pin`` (and ``net``) changed, whoever changed it: the
  firmware, the harness, or a reset.

``contention``
  A scheduled ``drive_gpio`` found the pin driven to the other level.

``stopped``
  The machine stopped before the time of the ``advance_time`` or
  ``run_until`` request ``reply_to``. ``runstate`` says why, for example
  ``shutdown``.

``reset``
  The machine was reset, by the harness or by anything else, the
  watchdog included.

Time
----

In real-time mode the machine runs on its own and the harness follows.
QEMU keeps virtual time close to the time of the host as well as it can;
nothing is exact to the cycle. A harness that does not know the time
leaves ``time_ns`` out of its requests.

In deterministic mode the machine is stopped whenever the harness does
not ask it to run, so the harness decides what happens at which time:
it sends its requests for the times to come and then lets the machine
run up to them. ``hello`` stops the machine if it runs.

With ``-icount`` the machine stops at exactly the time asked for, and the
same requests give the same events at the same times in every run.
Without it the machine stops shortly after that time, and virtual time
follows the host while the machine runs.

Disconnecting and resets
------------------------

When the harness disconnects, the levels and voltages it set stay, and so
do the requests that wait for their time. A machine that was running for
``advance_time`` is stopped. The time mode stays as well, until the next
``hello``.

A reset does not change what the harness has put on the pins, nor
virtual time.

The DEVKIT-MPC5744P
-------------------

The pins are the 155 pads, ``PA0`` to ``PJ10``. The board's parts are
nets: ``led-red``, ``led-green`` and ``led-blue`` (PC11 to PC13, lit when
low), ``sw1`` and ``sw2`` (PF12 and PF13, high when pressed). The ``sw1``
and ``sw2`` machine properties and the bridge put their levels on the
same pads, and the last one to do so wins. Letting go of a pad leaves it
floating: on the LED pads that takes the level of the LED's supply away
too.

The analog inputs are the sixteen channels of ADC_1, ``ADC1_AN0`` to
``ADC1_AN15``; ``potentiometer`` is the net of ``ADC1_AN6``. The
reference is the ``adc-vref-mv`` machine property. Its default of 3300 is
an assumption: the board can supply the converter from 3.3 V or 5 V.

Images, and the two ways to run them
------------------------------------

An ELF file is loaded with ``-kernel``. A raw image of the flash, as
``objcopy -O binary`` writes it, starts at its lowest address, which for
the usual linker scripts is the boot header at 0x00FA0000::

  -device loader,file=firmware.bin,addr=0xFA0000,force-raw=on

Without ``-icount`` virtual time is the time of the host: the firmware
runs at the speed of the board as far as timers can tell, and a harness
in real-time mode sees a LED that blinks at 1 Hz change every 500 ms,
give or take what the host's scheduler adds. ``-icount shift=4,align=on``
does the same with a clock that counts instructions.

With ``-icount shift=4,sleep=off -S`` and the deterministic time mode the
harness steps the firmware, and every event has the same time in every
run. Time jumps over the stretches in which the CPU waits for an
interrupt, so a second of an idle RTOS takes much less than a second.

``scripts/e200_sil.py`` is a harness for the command line, and its
``Bridge`` class a client for Python::

  scripts/e200_sil.py --socket /tmp/sil.sock read led-red
  scripts/e200_sil.py --socket /tmp/sil.sock watch --seconds 5
  scripts/e200_sil.py --socket /tmp/sil.sock step 250ms
  scripts/e200_sil.py --socket /tmp/sil.sock drive sw1 1

The UARTs and CAN are not on the bridge. They have host interfaces of
their own: ``-serial`` for LINFlexD_1 and LINFlexD_0, and the
``canbus0`` to ``canbus2`` machine properties for FlexCAN.

The state of the bridge is not migrated, so a machine with a bridge
cannot be saved or migrated.
