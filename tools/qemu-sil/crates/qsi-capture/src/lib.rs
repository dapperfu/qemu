//! Capture recording and interchange formats for the e200 SIL harness.
//!
//! e200 fork only. Not an upstream QEMU file. This crate never opens the
//! harness socket; it only writes what a client already observed.

mod csv_out;
mod jsonl;
mod measure;
mod native;
mod sigrok;
mod vcd_out;

pub use csv_out::{write_event_csv, write_wide_csv};
pub use jsonl::JsonlWriter;
pub use measure::{measure_channel, Measurement};
pub use native::{NativeHeader, NativeWriter, QSI_VERSION};
pub use sigrok::{write_sigrok, SigrokOptions};
pub use vcd_out::{write_vcd, VcdOptions};

use qsi_protocol::Observe;
use thiserror::Error;

#[derive(Debug, Error)]
pub enum CaptureError {
    #[error(transparent)]
    Io(#[from] std::io::Error),
    #[error(transparent)]
    Json(#[from] serde_json::Error),
    #[error(transparent)]
    Csv(#[from] csv::Error),
    #[error(transparent)]
    Zip(#[from] zip::result::ZipError),
    #[error("{0}")]
    Format(String),
}

#[derive(Clone, Debug)]
pub struct CaptureEvent {
    pub observe: Observe,
    /// Wall-clock observation time, optional, nanoseconds since UNIX epoch.
    pub wall_ns: Option<i64>,
}

impl CaptureEvent {
    pub fn from_observe(observe: Observe) -> Self {
        Self {
            observe,
            wall_ns: None,
        }
    }

    pub fn channel(&self) -> &str {
        self.observe.pin_name()
    }
}

/// Map a board value onto a VCD scalar. Unknown and floating states are
/// not collapsed to 0 or 1.
pub fn vcd_scalar(value: &str) -> vcd::Value {
    match value {
        "low" | "0" | "off" => vcd::Value::V0,
        "high" | "1" | "on" => vcd::Value::V1,
        "float" | "z" => vcd::Value::Z,
        _ => vcd::Value::X,
    }
}
