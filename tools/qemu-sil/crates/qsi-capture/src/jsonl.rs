// e200 fork only. Not an upstream QEMU file.

use crate::{CaptureError, CaptureEvent};
use serde_json::json;
use std::fs::File;
use std::io::{BufWriter, Write};
use std::path::Path;

pub struct JsonlWriter {
    out: BufWriter<File>,
}

impl JsonlWriter {
    pub fn create(path: impl AsRef<Path>) -> Result<Self, CaptureError> {
        Ok(Self {
            out: BufWriter::new(File::create(path)?),
        })
    }

    pub fn write_raw(&mut self, value: &serde_json::Value) -> Result<(), CaptureError> {
        serde_json::to_writer(&mut self.out, value)?;
        self.out.write_all(b"\n")?;
        Ok(())
    }

    pub fn write_event(&mut self, event: &CaptureEvent) -> Result<(), CaptureError> {
        let o = &event.observe;
        let mut rec = json!({
            "simulation_time_ns": o.t,
            "seq": o.seq,
            "pin": o.pin_name(),
            "id": o.id,
            "value": o.value,
        });
        if let Some(net) = &o.net {
            rec["net"] = json!(net);
        }
        if let Some(uv) = o.uv {
            rec["uv"] = json!(uv.get());
            rec["signal_type"] = json!("analog");
        } else {
            rec["signal_type"] = json!("digital");
        }
        if let Some(wall) = event.wall_ns {
            rec["wall_ns"] = json!(wall);
        }
        if o.contention {
            rec["contention"] = json!(true);
        }
        self.write_raw(&rec)
    }

    pub fn flush(&mut self) -> Result<(), CaptureError> {
        self.out.flush()?;
        Ok(())
    }
}
