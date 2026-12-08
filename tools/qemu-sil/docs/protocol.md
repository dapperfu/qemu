# e200 SIL protocol (qemu-sil)

e200 fork only. Not an upstream QEMU document.

The authoritative protocol reference is
[`docs/system/ppc/e200-sil.rst`](../../../docs/system/ppc/e200-sil.rst)
in the QEMU tree. This note is the Rust client's view of the same
JSON Lines version 2 codec.

## Transport

- Management: QMP (optional; lifecycle only).
- Hardware: Unix domain socket named by `-M …,sil=<chardev>`.
- UART / CAN / net: existing QEMU backends.

## Framing

One UTF-8 JSON object per line, at most 65536 bytes including the
newline. Every message has `v` (2), `type`, `seq`. QEMU stamps `t` in
virtual nanoseconds. Replies carry `ref`.

## Discovery

`HELLO` → `READY` lists `conns`, `nets`, `parts`, and `pads` (with
`lqfp` / `ball` when bonded). There is no pin database in Rust.

## Build

```text
make qemu-sil
make check-qemu-sil
```

The binary is `tools/qemu-sil/target/release/qemu-sil`.
