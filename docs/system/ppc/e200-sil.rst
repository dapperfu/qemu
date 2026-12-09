.. SPDX-License-Identifier: GPL-2.0-or-later

e200 software-in-the-loop harness interface
===========================================

This page belongs to the e200 fork of QEMU and is not an upstream QEMU
document.

The DEVKIT machines (:doc:`devkit-mpc5744p`, ``devkit-mpc5748g``) can give
a test harness outside QEMU the board's external signals: a plant model or
a test runner plays what is plugged into the board. It drives and samples
the nets at the connector pins, presses the board's buttons, turns its
potentiometer, injects faults, and steps virtual time in lock with the
machine. The firmware under test runs unchanged.

The harness never touches guest memory or the chip's registers. What it
drives goes through the board's nets to the pads, and the SIUL2 decides
from the pad's configuration (MSCR, IMCR) what the firmware reads; what
the firmware does reaches the harness the same way back. QMP keeps
managing the machine and qtest stays the tool for testing the device
models; neither is this protocol.

The model in layers
-------------------

``MCU pads``
  The SIUL2 (``hw/gpio/mpc57xx_siul2.c``) knows each pad from the
  reference manual's pin table: its package pin, its functions, whether
  it is input only. It tells the board what the pad drives (output
  buffer, GPIO level or a module that owns the pad, pull, input buffer)
  and takes back the level of the net.

``Board nets``
  ``hw/misc/e200_board.c`` holds the board's netlist, transcribed from the
  schematic of one board revision (``plans/devkit-*-nets.tsv``): which
  pad and which connector pins are on each net, the LEDs, buttons,
  potentiometers, transceivers, level translators and jumpers. The links
  that conduct with the jumpers as they are join nets into nodes; each
  node is resolved from what is on it (see `Resolution`_).

``Harness``
  ``hw/misc/e200_sil.c`` speaks the protocol below on a chardev, on the
  board nets only.

A firmware write goes MMIO, SIUL2 (MSCR, GPDO), pad drive, board node,
OBSERVE. A harness DRIVE goes board node, pad level, SIUL2 (input buffer,
IMCR), GPDI or the external interrupt logic, and the firmware.

Starting it
-----------

The interface is on the chardev that the ``sil`` machine property names::

  qemu-system-ppc -M devkit-mpc5744p,sil=sil,sil-strict=on \
      -chardev socket,id=sil,path=/tmp/sil.sock,server=on,wait=off \
      -icount shift=4,sleep=off -display none -kernel firmware.elf

Any chardev will do; a Unix socket is the usual one. One harness is
connected at a time.

``sil-strict=on``
  The machine does not start until a harness has said HELLO with the
  netlist hash of this board and its first CONTINUE; it runs in lockstep
  only; and it stops when the harness goes away. A run therefore never
  goes on with levels that nobody put on the pins. Conformance tests use
  strict mode.

``sil-sync-timeout-ms=N``
  An ERROR ``timeout`` when the harness leaves a SYNC unanswered this
  long, in host time. The machine stays stopped: lockstep never goes on
  by itself. Host time decides nothing the guest can see.

``-icount shift=N,sleep=off``
  Makes virtual time a count of executed instructions, which is what
  makes a lockstep run repeatable.

Framing
-------

The codec is JSON Lines (``E200SILCodec`` keeps the encoding apart from
what messages mean, so that another one can be added). Each message is one
JSON object on a line of its own, in UTF-8, ended by a line feed, at most
65536 bytes with the line feed; this holds in both directions. A longer
line is dropped whole and answered with ERROR ``line_too_long``; a line
that is not UTF-8, has a NUL byte, or is not exactly one JSON object is
answered with ERROR ``bad_json``. Either way ``ref`` is null, the line has
no effect, and the next line is read as usual. A frame may arrive in any
number of pieces; only the line feed ends it. Blank lines are ignored.

A field of the wrong type (``"mode": 1``, ``"release": 1``) is ERROR
``bad_request``; it is never taken for its default.

Every message has:

``v``
  The protocol version, 2. Any other value is ERROR ``version_mismatch``.

``type``
  The message type, in capitals.

``seq``
  An integer that grows with every message of a connection, in each
  direction. QEMU's count from 0 and grow by one in the order the harness
  receives them, the OBSERVEs inside an EDGE_BATCH included. The
  harness's have to grow: a ``seq`` that does not (one used twice, say)
  is ERROR ``bad_seq`` with that ``ref``, and the request has no effect.

``t``
  From QEMU, the virtual time in nanoseconds (``QEMU_CLOCK_VIRTUAL``) at
  which the message was sent. From the harness, on DRIVE, FAULT, SAMPLE
  and WAVE, the virtual time at which the request takes effect (now if it
  is left out), an integer; a time in the past is ERROR ``late``,
  anything but an integer ERROR ``bad_request``.

``ref``
  On answers, the ``seq`` of the request; ``null`` for a line that had no
  usable ``seq``.

Ordering
  Requests take effect in the order of their ``t``, and those for the same
  time in the order of their ``seq``, whatever their kind: a DRIVE, FAULT
  or SAMPLE that waits for its time and each step of a WAVE are played by
  one timer of the virtual clock, so a WAVE edge and a DRIVE at the same
  ``t`` take effect in the order the harness sent them. QEMU's messages
  for the same ``t`` are in the order of their ``seq``. One change can
  change several nets: their OBSERVEs come in the order of the board's
  netlist. With ``-icount`` the same requests give the same messages at
  the same times in every run; the qtest checks this by running a
  scenario twice and comparing every message but the ``session``.

Signals
-------

``J1-2``
  A connector pin, by connector and pin number as the schematic has them.
  Only pins with the role ``signal`` take DRIVE.

``net:NAME``
  A board net, by the schematic's net label.

``pad:PA3``
  An MCU pad, to SAMPLE and FAULT (``open``), never to DRIVE: a pad is
  driven through its net.

``part:SW1``, ``part:RV1``
  A button (DRIVE ``value`` 1 pressed, 0 released) or a potentiometer
  (``value`` 0 to 4095, its travel).

``led:D7-red``
  An LED, to SAMPLE and OBSERVE.

Messages of the harness
-----------------------

``HELLO``
  ``version`` (2), and to check what QEMU has: ``board``, ``rev``,
  ``soc``, ``map_hash`` (the first 16 hex digits of the SHA-256 of the
  board's netlist TSV; strict mode requires it). ``mode`` is ``free`` or
  ``lockstep``, ``quantum_ns`` the step of lockstep (1 ms by default),
  ``observe`` is ``events`` or ``batch`` (lockstep only).
  ``on_disconnect`` is ``release`` (default: let go of every drive and
  fault when the harness goes away) or ``hold`` (keep the last stimuli).
  A HELLO that does not fit is refused with ``version_mismatch``,
  ``board_mismatch`` or ``map_mismatch`` and has no effect. QEMU answers
  READY.

``RESET``
  At once (at a boundary in lockstep): QEMU lets go of everything the
  harness put on the board (drives, faults, requests waiting for their
  time, waves), resets the machine and answers RESET_DONE. A reset that
  does not come from the harness (a watchdog, the firmware, QMP
  ``system_reset``) resets the board's MCU only: the plant is outside the
  board, so drives, faults, waves and requests for later stay.

``DRIVE``
  ``id``, and ``value`` 0 or 1 with ``mode`` ``strong`` (default) or
  ``weak``; ``mode`` ``analog`` with ``mv`` or ``uv``, from 0 to the
  I/O supply (ERROR ``out_of_range`` beyond); ``value`` null or ``mode``
  ``release`` lets go. ACK, with ``contention`` when the net now has
  drivers that disagree, or ``scheduled`` for a later ``t``.

``SAMPLE``
  ``id``; SAMPLE_RESULT now, or at ``t``.

A DRIVE, FAULT or SAMPLE for later is checked when it arrives, and refused
then if it is wrong; ACK ``scheduled`` means it will take effect. At most
4096 wait at a time; one more is ERROR ``queue_full`` and has no effect,
nothing is dropped silently. A long periodic stimulus is a WAVE, which
takes no room in that queue.

``FAULT``
  ``id`` and ``fault``: ``stuck_low``, ``stuck_high`` (overrides every
  driver), ``short_gnd``, ``short_supply``, ``open`` (cuts the pad from
  its net: the pad hears only its own pull, the net keeps what is
  outside), ``contention`` (an outside driver fighting the level the net
  has), ``analog_out_of_range`` with ``mv`` (a voltage beyond the
  supply), ``none``. ACK.

``CONTINUE``
  Lockstep: ``ref`` is the ``seq`` of the last SYNC; the machine runs to
  ``until`` (default: the last boundary plus the quantum) and stops.

``WAVE``
  A compact waveform the virtual timer plays on a net or connector pin,
  so a long free-running signal does not fill the deferred ``DRIVE``
  queue. ``shape`` is ``square`` (``period_ns``, ``high_ns``, ``count``),
  ``sine`` / ``triangle`` / ``sawtooth`` (``period_ns``, ``step_ns``,
  ``offset_uv``, ``amplitude_uv``, ``count``) or ``ramp`` (``from_uv``,
  ``to_uv``, ``duration_ns``, ``step_ns``). ``release`` true lets go of
  the net when the wave ends. ``t`` schedules the start. ACK, with
  ``scheduled`` when ``t`` is still to come. A net has one wave: a new
  WAVE on it takes the place of the one it has. A wave whose last step
  would come after the last virtual time there is (2^63 - 1 ns) is ERROR
  ``out_of_range``.

``CANCEL``
  ``ref``: the ``seq`` of a DRIVE, FAULT or SAMPLE whose time has not
  come, or of a WAVE that is scheduled or playing. At once (``t`` is
  ERROR ``bad_request``). The request is forgotten (a cancelled SAMPLE
  gives no SAMPLE_RESULT); a wave that plays stops as if it had run out,
  the net keeping the level it has, or let go when the wave said
  ``release``; one that has not started leaves the net as it is.
  ACK with ``cancelled``, the type of what was cancelled, and ``at`` (its
  time) or ``started`` (for a WAVE). ERROR ``bad_ref`` when nothing
  scheduled or playing has that ``seq``: it took effect already, ended,
  was cancelled or was refused.

``PWM_CONFIG``
  Known to the protocol and refused as ``unsupported``: no timer or PWM
  *output* is modelled at the pins yet (FlexPWM, eTimer, eMIOS). A PWM
  driven by the firmware on a GPIO shows as the OBSERVE edges of the pin.
  An external PWM from the harness uses ``WAVE`` ``square``.

Messages of QEMU
----------------

``READY``
  ``session``, ``version`` (2), ``machine`` (the QEMU machine type),
  ``soc`` (the MCU), ``cores`` (each CPU with ``index``, ``model``, the
  exact core, and ``type``, its QOM type), ``board``, ``rev``,
  ``source`` (the schematic), ``map_hash``, ``codec``, ``mode``,
  ``quantum_ns``, ``strict``, ``on_disconnect``, ``timebase``,
  ``io_mv``, ``max_line``, ``max_deferred``, ``features``,
  ``unsupported`` (with the reason), ``faults`` and ``waves`` (the
  ``fault`` and ``shape`` values FAULT and WAVE take), ``queues``,
  ``reset``, ``migration``, ``conns`` (every connector pin with its
  ``role``, ``net`` and ``fidelity``), ``nets``, ``parts``, ``pads``
  (each pad with ``pad``, ``net``, ``fidelity``, and when bonded
  ``lqfp`` and ``ball`` from the SIUL2 pin table), ``buses`` (each
  transceiver and UART bridge line with ``part``, ``kind`` ``can``,
  ``lin``, ``flexray`` or ``uart``, ``net``, and ``pin``, ``chip`` and
  ``supply`` or ``direction``). READY reports only what the model
  knows; it is one frame, so at most 65536 bytes.

  ``timebase``
    ``unit`` ns, ``clock`` virtual, ``icount``, ``ns_per_insn`` (with
    ``-icount``), ``resolution_ns`` 1, ``default_quantum_ns``,
    ``sync_timeout_ms`` (0: none) and ``order`` ``t,seq``.

  ``queues``
    ``line`` (65536), ``deferred`` (4096) and ``deferred_used``,
    ``waves`` (one per net), ``edge_batch_bytes`` (the longest
    EDGE_BATCH frame, 65536).

  ``reset``
    ``generation``, the resets of the machine since it was created (the
    power-on reset is the first), ``on_harness_reset`` ``release`` and
    ``on_machine_reset`` ``keep`` (see RESET).

  ``migration``
    ``while_attached`` false, ``when_detached`` (whether the board and
    the interface could be migrated once the harness disconnects) and
    ``reasons``. See `Snapshots and migration`_.

  ``fidelity``
    How closely the model follows a pin: ``edge`` (digital levels
    resolved at the virtual time of each change, ideal drivers),
    ``analog`` (as ``edge``, and an ideal converter reads the voltage),
    ``route`` (a bus line: route, supply and idle level only; the
    traffic goes through a host interface of its own), ``rail`` (a supply
    or ground) or ``none`` (not connected, or not resolved from the
    schematic). It is what the pin can have; a pad that a module owns at
    run time still shows as ``periph`` (see `Fidelity limits`_).

``RESET_DONE``
  ``cause`` ``harness`` (``ref`` the RESET) or ``machine`` (a watchdog,
  the firmware, QMP; ``ref`` null), ``generation`` (as in READY), and
  ``signals``: every net as it is after the reset.

``OBSERVE``
  A net or an LED changed. ``id``, ``value``, ``uv`` (the node's voltage
  in microvolts, null when it has none), ``conns``, ``net``, ``cause``
  (``mcu``, ``harness``, ``part``, ``fault``, ``config``, ``reset``),
  ``contention`` if any; for a net with a pad, ``pad``, ``function``
  (what its MSCR[SSS] selects, as the pin table names it) and
  ``direction`` (``out``, ``in``, ``periph`` for a module that owns the
  pad, ``off``, ``null`` for a reserved SSS).

``EDGE_BATCH``
  In ``batch`` mode, the OBSERVEs of a quantum in ``edges``, in order,
  each with its own ``seq`` and ``t``, sent before its SYNC. A quantum
  whose edges do not fit in one frame gives several EDGE_BATCHes as it
  runs: all but the last of the quantum have ``more`` true. The SYNC's
  ``events`` counts the edges of all of them.

``SYNC``
  Lockstep: the machine is stopped at ``t``, boundary ``boundary``;
  ``events`` counts the OBSERVEs since the last SYNC; ``stopped`` names
  the run state if something else stopped the machine first.

``SAMPLE_RESULT``
  As an OBSERVE, plus ``led`` for an LED and ``adc``: for each converter
  input on the node, ``input``, ``code``, ``bits`` and ``vref_uv`` (the
  code the converter would give now), and ``undefined`` if the node has
  no voltage.

``DIAG``
  ``code`` ``undefined_read``: the firmware read a pad whose level is
  undefined (it read 0, which the hardware does not promise);
  ``contention``: a timed DRIVE made drivers disagree.

``ACK``, ``ERROR``
  ERROR has ``code``, ``message`` and ``rejected``, the refusals so far.
  A refused request has no effect. The codes: ``bad_json``,
  ``line_too_long``, ``bad_request``, ``bad_seq``, ``version_mismatch``,
  ``board_mismatch``, ``map_mismatch``, ``not_ready`` (before HELLO),
  ``unknown_type``, ``unknown_signal``, ``not_drivable``, ``bad_value``,
  ``out_of_range``, ``late``, ``queue_full`` (4096 requests wait for
  their time already), ``busy``, ``wrong_mode``, ``bad_ref``,
  ``unsupported``, ``timeout``. A harness should take a code it does
  not know as a refusal like any other.

Lockstep
--------

After HELLO with ``mode`` ``lockstep`` the machine is stopped and QEMU
sends SYNC at the time it stopped. At each SYNC the harness looks at what
changed, sends its DRIVE, FAULT and SAMPLE requests (a ``t`` within the
next quantum takes effect at exactly that time, during the run), and
answers CONTINUE. QEMU applies what is due, runs to the next boundary,
reports what changed, stops, and sends the next SYNC.

Disconnecting, reconnecting, backpressure
-----------------------------------------

When the harness goes away, everything it put on the board is let go
(with ``on_disconnect`` ``hold``, its drives and faults stay), the
requests waiting for their time and the waves are dropped, and a machine
in lockstep or strict mode stops. A frame it had half sent and the edges
of a quantum not yet reported are dropped with the session. A harness
that connects again starts a new session with HELLO; the machine stays
stopped until its CONTINUE.

QEMU writes every message whole; a harness that reads slowly holds the
machine up, and nothing is dropped or reordered, in ``events`` and in
``batch`` mode alike. The qtest reads 3000 edges of one quantum through
a small socket buffer, slowly, and finds every ``seq``. Host time plays
no part in what the guest sees; it only paces the harness.

Snapshots and migration
-----------------------

A connected harness blocks migration, ``savevm`` and every other
snapshot, with a migration blocker whose reason ``query-migrate`` lists
under ``blocked-reasons``: its session is a live connection, with its
sequence numbers and what it scheduled, which cannot go to another QEMU.
To save a machine, disconnect the harness first (``on_disconnect``
``hold`` keeps its drives and faults on the board), save, and connect
again; the new session starts with HELLO.

Once the harness has gone, nothing of its session is left to save. The
interface keeps across sessions the count of lockstep boundaries (SYNC
``boundary`` goes on from it), the reset ``generation``, the count of
refusals and the LEDs as they were last reported; these are migrated.
The drives, faults, parts, jumpers and resolved levels of the nets
belong to the board nets (``hw/misc/e200_board.c``), which have no
migratable state yet, so a DEVKIT machine cannot be saved or migrated
until they do; READY ``migration`` says so.

Resolution
----------

The sources on a node, from the strongest: rails and faults that stick or
short the net; a pad's push-pull or module driver, a pressed button, a
transceiver or UART bridge receiver, the harness; a potentiometer wiper;
pull resistors (the pad's internal pull, the board's). The strongest class
present decides. Sources of that class that disagree make the node
``conflict``; a disagreement among the two strongest classes is reported
as ``contention``. Nothing on the node: ``float``. A pad hears ``low`` or
``high``; anything else (``float``, ``conflict``, ``periph``,
``between``) is undefined, and a firmware read of it is a DIAG.

Fidelity limits
---------------

- Drivers are ideal within their class: no output impedance, no voltage
  drop, no rise time; a level changes at the instant its cause does.
- An analog voltage reads as 0 below 35 % and as 1 above 65 % of the I/O
  supply (``between`` in the middle). The MPC57xx data sheet thresholds
  are not among the reference documents.
- An LED is a load that lights while its node is driven to its active
  level, and adds no level of its own; the leakage of its series
  resistor is not modelled.
- Level translators conduct both ways with no delay; their output drive
  and their 5 V option are not modelled.
- A pad that a module owns (UART, CAN, ...) shows as ``periph``: the
  modules send their data through their own host interfaces, not as edges
  on the pins, and they do not look at the IMCRs.
- An ADC input converts the node's voltage against its reference rail as
  an ideal converter, ``uv * 2^bits / vref_uv``, rounded down; an
  undefined node converts as 0.
- Transceivers, the SBC and the OpenSDA bridge are only as much as their
  routes, their supply and their idle receiver level: no bus timing, no
  SBC watchdog or SPI registers.

UARTs and CAN
-------------

The UARTs and CAN are not on the harness. They have host interfaces of
their own: ``-serial`` for the LINFlexD the board wires to OpenSDA and to
its LIN transceiver, and the ``canbusN`` machine properties for FlexCAN
(:doc:`devkit-mpc5744p`, :doc:`../devices/can`). The board connects them
only where the netlist routes them to a powered transceiver.

The usual CAN form is a SocketCAN interface name on ``canbusN``. QEMU
creates the bus and ``can-host-socketcan``. Use a real ``canN`` when you
want frames on the physical network (best for real-time / HIL
observation); ``vcanN`` stays on the host. Host ``ip link`` create and
up are outside QEMU but are documented with the machine::

  qemu-system-ppc -M devkit-mpc5744p,canbus0=can0 -kernel firmware.elf
  qemu-system-ppc -M devkit-mpc5744p,canbus0=vcan0 -kernel firmware.elf

The long form keeps explicit ``-object`` endpoints. ``can-host-candump``
writes every frame on the bus to a file in the ``candump -l`` format::

  qemu-system-ppc -M devkit-mpc5744p,canbus0=canbus0 \
      -object can-bus,id=canbus0 \
      -object can-host-socketcan,id=canhost0,if=vcan0,canbus=canbus0 \
      -object can-host-candump,id=canlog0,file=vcan0.log,if=vcan0,canbus=canbus0 \
      -kernel firmware.elf

``canplayer`` and ``log2asc`` read ``vcan0.log``. ``candump -L`` prints
the same lines. See :doc:`../devices/can`.

``scripts/e200_sil.py`` is a client for Python and a harness for the
command line, with a stimulus runner and a machine-readable log::

  scripts/e200_sil.py --socket /tmp/sil.sock --nets \
      plans/devkit-mpc5744p-nets.tsv info
  scripts/e200_sil.py --socket /tmp/sil.sock sample J1-2
  scripts/e200_sil.py --socket /tmp/sil.sock drive part:SW1 1
  scripts/e200_sil.py --socket /tmp/sil.sock --nets \
      plans/devkit-mpc5744p-nets.tsv run stimulus.json --log run.jsonl

The Rust laboratory CLI lives in the separate
`qemu-eabivle-sil <https://github.com/dapperfu/qemu-eabivle-sil>`_
repository. Meson does not build it. Point ``SIL_SRC`` at an absolute
checkout and build from this tree (or build that repo on its own)::

  SIL_SRC=/projects/qemu-eabivle-sil make qemu-sil
  SIL_SRC=/projects/qemu-eabivle-sil make check-qemu-sil

  /projects/qemu-eabivle-sil/target/release/qemu-eabivle-sil \
      --socket /tmp/sil.sock pin list
  /projects/qemu-eabivle-sil/target/release/qemu-eabivle-sil \
      --socket /tmp/sil.sock pin set PA3 high

``tests/e200/sil_harness.py`` runs a firmware end to end in strict
lockstep (``make -C tests/e200 check-sil``), twice, and compares the logs.

