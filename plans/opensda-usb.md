# OpenSDA on the USB bus: emulating the DEVKIT's debug and flash interface

Companion to `plans/qemu-mpc5744p.md`, which has the OpenSDA serial bridge
as an open item (Open items, and S1/S2). This plan covers the rest of the
OpenSDA interface: the flash and debug channel that the host tools use to
program the chip, and how QEMU can present it on a USB bus so that the
same host tools run unchanged against the emulator.

Fork only. Nothing here goes to qemu-devel. The USB device is an e200
fork file and says so in its header.

## What the board really presents

The first draft assumed the OpenSDA interface was CMSIS-DAP with a mass
storage volume. Checked against the board on this host, that was wrong.
The OpenSDA device is a P&E Microcomputer device, not a DAPLink one.

The device attached here (`lsusb -v -d 1357:0089`, serial `SDA51746E56`):

| Interface | Class | Name string | Endpoints |
|---|---|---|---|
| 0 | CDC ACM (2/2/0) | PEMicro/Freescale - CDC Serial Port | interrupt IN 0x85, 16 B |
| 1 | CDC data (10) | (none) | bulk IN 0x83, bulk OUT 0x04, 16 B |
| 2 | vendor (255/255/255) | PEMicro/NXP POWER Debug App | bulk IN 0x81, bulk OUT 0x02, 64 B |

- There is no mass storage interface. Flashing is not drag and drop on
  this board.
- The CDC pair is the board's serial console. It is what `serial0`
  (LINFlexD_1) already stands for in `hw/ppc/devkit_mpc5744p.c`.
- The vendor interface is the debug channel. It carries the P&E packet
  protocol, and that protocol is the one this plan has to match.

Device: `bcdDevice 8.00`, self powered, `MaxPower 464mA`, one
configuration.

The host tools in `/opt/e200-toolchain/bin` use that channel:

- `opensda-server` is the P&E GDB server for Power devices (version
  6.51.00.00). It runs with `-interface=OPENSDA`, and
  `-showhardware` lists this device as `USB1 : OpenSDA (51746E56)`.
  It serves the GDB remote protocol on TCP port 7224 by default and loads
  `gdi/unit_ngs_ppcnexus_internal.so` for the Nexus target side. That
  library directory is not in this checkout.
- `opensda` is a client for that server. Its subcommands are `flash`,
  `verify`, `erase` and `help`. Its help text names the packets it sends:
  `vFlashErase`, `vFlashWrite`, `vFlashDone`, `qCRC` (optional), and the
  monitor command `reset`. It also takes `-v`, which shows the protocol
  packets.

The DEVKIT-Makefile of the main plan calls the flasher `osf`
(`osf flash <elf>`). The tool installed here is `opensda`, and
`/tun/projects/DEVKIT-Makefile` was not found when this plan was written.
Check which name the Makefile uses before wiring the tests.

## Decisions

- **OS1. Emulate the P&E debug interface, not CMSIS-DAP.** The vendor
  interface above is the target. A CMSIS-DAP device would not be found or
  used by `opensda-server`.
- **OS2. Back the interface with the GDB remote protocol engine.** The
  server already speaks RSP to the tools. QEMU's gdbstub
  (`gdbstub/`, `target/ppc/gdbstub.c`) speaks RSP too, so the emulated
  device translates P&E packets into the same operations the stub uses
  (memory read and write, registers, halt, step, continue). Flash
  programming goes through the chip's flash model, not through a plain
  RAM write (see O1 and the flash note below).
- **OS3. The USB device sits on a board-level host controller.** On the
  real board OpenSDA is a separate chip, so the device goes on an xhci or
  ehci that the machine owns, as a board part, not as a part of the SoC.
  It shows up on the guest's USB bus. Making it visible to the host
  (usbredir or USB/IP) is a later, separate step (O5).
- **OS4. The P&E protocol is recorded from captures of the user's own
  board.** The packet formats come from `usbmon` captures of
  `opensda-server` talking to the DEVKIT, and from `opensda -v`. The
  P&E binaries are not disassembled into the fork, and no code from them
  is copied. The capture is the spec, and it lives in the fork as a
  description and as test data.

## Flash note

`devkit_load_pflash()` in `hw/ppc/devkit_mpc5744p.c` loads the code flash
with `rom_add_blob_fixed()`. That is read only. `vFlashWrite` and
`vFlashDone` must change the flash contents, so they have to go through the
flash model: its program and erase sequences, its block lock state, and its
ECC. Until that model exists, the GDB path can write only RAM. The plan
puts the flash model on the critical path for O1 and O2 (see Q10 in
`plans/qemu-mpc5744p.md`, "Safety and flash").

The erase behaviour is part of the contract. The help text says P&E's
server, and the local one, erase the whole flash module at `vFlashDone`.
The emulator must do the same, or the tests will pass against QEMU and
fail on the board.

## Milestones

- [ ] **O0. Capture the protocol.** On the DEVKIT with root access, record
      `usbmon` traffic on bus 1 device 66 while `opensda flash -v`,
      `opensda verify`, `opensda erase` and `reset` run. Write the packet
      framing (the 64-byte bulk frames on 0x81 and 0x02) into
      `docs/system/ppc/opensda.rst` as observed behaviour. Save the
      captures, and the `-v` transcripts, under `tests/e200/opensda/`.
      Nothing else can start until this is done.
- [ ] **O1. RSP path with no USB.** Give the gdbstub the `vFlashErase`,
      `vFlashWrite`, `vFlashDone`, `qCRC` and `qRcmd,reset` packets the
      tools send, backed by the flash model. Then run
      `opensda -s 127.0.0.1:<port> flash image.hex` against
      `qemu-system-ppc -machine devkit-mpc5744p -S -gdb tcp::<port>`. This
      is the first useful hook, since an external program can already
      flash the emulator. The tests are in `tests/e200/`, next to the
      existing serial round trips.
- [ ] **O2. Vendor debug interface.** A new `hw/usb/dev-opensda.c` with
      the board's descriptors, byte for byte: VID 0x1357, PID 0x0089,
      bcdDevice 8.00, the three interfaces and their strings, and the two
      bulk endpoints of interface 2. It decodes the P&E frames from O0
      and forwards them to the RSP engine of O1. The qtest for it goes in
      `tests/qtest/`: enumeration, descriptor match, a frame round trip.
- [ ] **O3. CDC interfaces.** Interfaces 0 and 1 reuse `dev-serial.c` on
      the `serial0` chardev, so the console and the debug device share one
      device. The qtest checks the line coding and the break.
- [ ] **O4. Host tools against the device.** `opensda-server
      -interface=OPENSDA` finds the emulated device on a bus that
      `-showhardware` can see, and `opensda flash`, `verify` and `erase`
      pass against it. The test runs the same script against the board and
      against QEMU and compares the transcripts, as S4 does for serial.
- [ ] **O5. Host visibility (later).** Expose the emulated device to the
      host with usbredir (`-device usb-redir`) or USB/IP, so that the host
      `opensda-server` sees it without a guest. Not needed for O1 to O4.

## Open items

- The P&E frame format above the 64-byte bulk packets. O0 settles it.
- Whether `opensda-server` checks the device's serial number or only the
  interface strings. The serial `SDA51746E56` is the board's, so the
  emulated device should use its own serial, and this check decides which
  one the tools accept.
- Whether `gdi/unit_ngs_ppcnexus_internal.so` has to be present on the
  host for `opensda-server` to start, and whether it can be copied into
  the fork's tests. It is not in this checkout.
- Whether the server sends `qCRC`. `opensda` falls back to read back when
  it does not, and the `--full-check` option matters for the erase test.
- Flash timing. `opensda erase` can take about 100 s on the MPC5744P code
  flash. The emulator must not turn that into a timeout failure, and the
  tests need a way to skip the full erase.

## Risks

- The protocol is proprietary. The plan limits what is taken from the
  device to what the board does on the bus, and to what the tools send
  and receive. This is the same position as the serial and CAN bridges.
- Matching the real flash model is hard, and the erase rules are unusual.
  O1 must not be called done until a flash, a verify and an erase pass on
  the emulator with the same transcripts as on the board.
- A board-level USB model changes the machine's device tree. Machines
  that do not use it must not change, so the device is opt-in on
  `devkit-mpc5744p`.

## Capture status (2026-12-06)

O0 is partly done. A `usbmon` capture of `opensda verify` on bus 1,
device 66, shows the following. The text is from the captures made on
this host and does not yet cover the whole protocol.

- Transfers: bulk OUT on 0x02 and bulk IN on 0x81, 256-byte URBs, of
  which the frames are the first bytes. Control transfers on endpoint 0
  come from the host driver and are not part of the protocol.
- Host to device frames start `aa 55`, then a 16-bit big-endian length,
  then the payload. Some frames start `bb 66` instead.
- Device to host frames start `99 66`, then a 16-bit big-endian length,
  then the payload. Responses to memory reads start `88 a5`.
- The identification reply, to command `01 0b`, is
  `P&E,3,51746E56,None,0,0,Jan ...` followed by the version string
  `1.10`.
- Most of the payloads are opaque here: `0f 69 ...`, `0f 65 ...`,
  `0f 66 ...` and `0f 87 ...` commands carry target-side accesses, and
  the replies carry data. Their meaning is not decoded yet.
- The complete descriptor set is kept in the scratchpad of the session
  that made the capture. It is 116 bytes, the device descriptor plus one
  configuration of 98 bytes.

The flash path (`vFlashWrite`, `vFlashDone`) is not captured. That needs
a `opensda flash` run against the board. It was not run, because another
session uses the same board (its `opensda-server` runs from the
DEVKIT-MPC5744P examples worktree).
