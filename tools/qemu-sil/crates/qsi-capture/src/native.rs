// e200 fork only. Not an upstream QEMU file.

//! Native `.qsi` recording: a JSON header line plus the raw event JSONL.
//! Standard interchange formats remain mandatory for ordinary analysis.

use crate::{CaptureError, CaptureEvent};
use serde::{Deserialize, Serialize};
use serde_json::json;
use std::fs::File;
use std::io::{BufWriter, Write};
use std::path::Path;

pub const QSI_VERSION: u32 = 1;

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct NativeHeader {
    pub qsi: u32,
    pub map_hash: Option<String>,
    pub session: Option<String>,
    pub board: Option<String>,
    pub soc: Option<String>,
    pub firmware: Option<String>,
}

impl Default for NativeHeader {
    fn default() -> Self {
        Self {
            qsi: QSI_VERSION,
            map_hash: None,
            session: None,
            board: None,
            soc: None,
            firmware: None,
        }
    }
}

pub struct NativeWriter {
    out: BufWriter<File>,
}

impl NativeWriter {
    pub fn create(path: impl AsRef<Path>, header: &NativeHeader) -> Result<Self, CaptureError> {
        let mut out = BufWriter::new(File::create(path)?);
        let mut h = serde_json::to_value(header)?;
        h.as_object_mut()
            .unwrap()
            .insert("format".into(), json!("qsi"));
        serde_json::to_writer(&mut out, &h)?;
        out.write_all(b"\n")?;
        Ok(Self { out })
    }

    pub fn write_event(&mut self, event: &CaptureEvent) -> Result<(), CaptureError> {
        let o = &event.observe;
        let rec = json!({
            "t": o.t,
            "seq": o.seq,
            "id": o.id,
            "value": o.value,
            "net": o.net,
            "pad": o.pad,
            "uv": o.uv.map(|v| v.get()),
            "cause": o.cause,
            "contention": o.contention,
            "wall_ns": event.wall_ns,
        });
        serde_json::to_writer(&mut self.out, &rec)?;
        self.out.write_all(b"\n")?;
        Ok(())
    }

    pub fn flush(&mut self) -> Result<(), CaptureError> {
        self.out.flush()?;
        Ok(())
    }
}
