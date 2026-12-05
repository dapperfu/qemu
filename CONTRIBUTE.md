# Contributing to the e200 / VLE fork of QEMU

This file belongs to the e200 fork and is not an upstream QEMU file. It
is about the fork only. To contribute to QEMU itself, follow
`docs/devel/submitting-a-patch.rst` and send nothing from this branch.

## Who is behind this

The fork has one developer: a stay-at-home dad who is a controls
engineer by trade. The only hardware on hand is a DEVKIT-MPC5744P, a
$100 board. There is no lab, no second board, no commercial compiler
licence and no employer's code base to try the emulator on.

That sets the limits of what has been checked. Everything in the fork
was tested against that one board, with small test images built by the
e200/VLE fork of LLVM. Whatever that combination does not exercise has
only been checked against the manuals, by an AI agent reading them (see
`README.e200`).

So the most useful contributions are not patches. They are the things
one person with one board cannot do.

## Where to send it

Open an issue at https://github.com/dapperfu/qemu/issues. That is the
only channel. Do not use the QEMU mailing lists or the upstream GitLab
tracker for anything about this fork: the people there do not maintain
it and cannot help with it.

## Run your existing code on it

This is the biggest help you can give.

If you have firmware for an MPC5744P, run it:

    qemu-system-ppc -M devkit-mpc5744p -display none -serial stdio \
        -kernel your-image.elf

Images from any compiler are wanted, and the ones the fork has never
seen are wanted most:

- GCC (the NXP S32 Design Studio toolchain, or any other powerpc-eabivle
  build)
- Wind River Diab
- Green Hills MULTI

Each compiler picks different instructions, different VLE encodings,
different SPE and floating-point sequences and a different startup. The
fork's own tests are all built with one compiler, so a second one is
likely to reach decoder paths and register accesses that nothing has
reached yet.

What to report when it goes wrong:

- the compiler and its version, and the flags that select the core
  (`-mcpu`, `-mvle`, SPE/EFPU options)
- the QEMU command line and the commit you built
- where it stops: the faulting address and the instruction bytes there,
  or the peripheral register that reads back wrong. `-d in_asm,int` and
  `-d guest_errors,unimp` show most of it.
- what the real part does at the same point, if you can tell

A report that it works is useful as well. "Diab 5.9 image, boots and
runs the CAN stack" is information the fork does not have today.

Do not post code or binaries you have no right to share. A few
instructions cut down to a small reproducer are better than a
production ELF anyway, and they can go into `tests/e200/` as a
regression test.

## Test on your own board

If you own a DEVKIT-MPC5744P, run the same image on the board and in
QEMU and compare. The fork treats the board as the reference: where the
board and a manual disagree, the emulator is supposed to follow the
board. A second board tells us whether a difference is the model or one
particular piece of silicon.

`tests/e200/` has guest programs that print their results on the serial
port, so the two logs can be compared directly. See
`tests/e200/Makefile` for how they are built and run.

## Test on something other than the MPC5744P

Only the MPC5744P is modelled as a machine, because it is the only part
there is a board for here. The instruction set is not specific to it,
though. VLE, SPE, SPE2 and EFPU2 were implemented from the reference
manuals, and one microcontroller cannot show whether the manuals were
read correctly: it has one core, and it only confirms the instructions
its own test programs happen to use.

If you have another e200 part on your desk (another MPC57xx, an
MPC56xx, an SPC5), the CPU-level tests are the place to start. They
need little more than a serial port, so they can be ported to another
board without the MPC5744P peripherals. A result that differs from
QEMU's is either a mistake in how a manual was read, or a real
difference between cores that the CPU models should have. Both are
worth knowing about.

The same goes for the documentation. If you know one of these parts
well and something in the code or its comments cites a manual wrongly,
say so, with the section or table that says otherwise.

## Code

Fixes are welcome, but a failing test case is worth more than the fix:
it stays in the tree and keeps the behaviour pinned down.

Bear in mind what this fork is. The e200 work is AI-generated and says
so in every commit. QEMU does not accept AI-generated contributions, so
nothing here goes upstream, and a change made here should not be sent
to qemu-devel either.
