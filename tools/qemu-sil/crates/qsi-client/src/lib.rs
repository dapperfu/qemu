//! Async client for the e200 software-in-the-loop harness socket.
//!
//! e200 fork only (github.com/dapperfu/qemu, branch e200-vle-mpc5744p).
//! Not an upstream QEMU file. Pin traffic uses the harness chardev;
//! [`qmp::Qmp`] is only for machine lifecycle.

mod client;
mod inventory;
mod qmp;

pub use client::{Client, DigitalState, Error, Event};
pub use inventory::{
    Conn, Endpoint, Inventory, Pad, Part, Ready, ResolveError, Resolved, Unsupported, VrefMap,
};
pub use qmp::Qmp;
pub use qsi_protocol::{
    AdcReading, Continue, Drive, FaultKind, Frame, Hello, Microvolts, Observe, Voltage, Wave,
    WaveShape,
};
