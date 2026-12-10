# Baseline QEMU build and tests

Recorded before any e200 machine or CPU model was added.

| Item | Result |
|---|---|
| Configure | `./configure --target-list=ppc-softmmu` |
| Binary | `build/qemu-system-ppc` |
| Build | `ninja -C build` completed, exit 0 |
| `meson test --suite qtest-ppc` in the sandbox | 5 tests killed by SIGSEGV, then the runner hit `PermissionError` on `killpg`. Treated as an environment failure. |
| Same suite outside the sandbox | Ok 16, Fail 0, exit 0. Log summary retained below. |
| `check-tcg` | Not run. This configure built `ppc-softmmu` only and did not register a TCG test suite. |

## Unsboxed qtest-ppc summary

```
Ok:                16
Fail:              0
EXIT:0
```

These results are pre-existing upstream behavior on this host. They are not e200 verification.

A first configure attempt failed while installing `qemu.qmp` because the sandbox could not reach PyPI. The successful configure used unrestricted network access.
