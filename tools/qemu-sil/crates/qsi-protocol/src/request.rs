// e200 fork only. Not an upstream QEMU file.

//! Requests the harness sends. QEMU applies a `DRIVE` with no `t` when
//! it reads the line, and a `t` in the future from the virtual clock.

use crate::frame::{encode_line, object, ProtocolError};
use crate::units::Microvolts;
use serde_json::{json, Value};

#[derive(Clone, Debug)]
pub struct Hello {
    pub mode: Option<String>,
    pub quantum_ns: Option<i64>,
    pub observe: Option<String>,
    pub map_hash: Option<String>,
    pub board: Option<String>,
    pub rev: Option<String>,
    pub soc: Option<String>,
    /// `release` or `hold`. Omitted on a QEMU that has not been told.
    pub on_disconnect: Option<String>,
}

impl Default for Hello {
    fn default() -> Self {
        Self {
            mode: Some("free".into()),
            quantum_ns: None,
            observe: None,
            map_hash: None,
            board: None,
            rev: None,
            soc: None,
            on_disconnect: None,
        }
    }
}

impl Hello {
    pub fn lockstep(quantum_ns: i64) -> Self {
        Self {
            mode: Some("lockstep".into()),
            quantum_ns: Some(quantum_ns),
            ..Self::default()
        }
    }
}

pub fn hello_line(seq: i64, hello: &Hello) -> Result<String, ProtocolError> {
    let mut map = object(seq, "HELLO");
    map.insert("version".into(), json!(crate::VERSION));
    if let Some(mode) = &hello.mode {
        map.insert("mode".into(), json!(mode));
    }
    if let Some(q) = hello.quantum_ns {
        map.insert("quantum_ns".into(), json!(q));
    }
    if let Some(o) = &hello.observe {
        map.insert("observe".into(), json!(o));
    }
    if let Some(h) = &hello.map_hash {
        map.insert("map_hash".into(), json!(h));
    }
    if let Some(b) = &hello.board {
        map.insert("board".into(), json!(b));
    }
    if let Some(r) = &hello.rev {
        map.insert("rev".into(), json!(r));
    }
    if let Some(s) = &hello.soc {
        map.insert("soc".into(), json!(s));
    }
    if let Some(d) = &hello.on_disconnect {
        map.insert("on_disconnect".into(), json!(d));
    }
    encode_line(&Value::Object(map))
}

/// What a digital or analog `DRIVE` asks the board to do.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Drive {
    /// Strong high or low. `open-drain-low` is this with value 0: the
    /// board model has no separate open-drain strength.
    Strong(u8),
    Weak(u8),
    /// External driver disconnected. `z` and `open-drain-release`.
    Release,
    Analog(Microvolts),
    /// A button (0 or 1) or a potentiometer (0 to 4095).
    Raw(i64),
}

impl Drive {
    pub fn line(&self, seq: i64, id: &str, t: Option<i64>) -> Result<String, ProtocolError> {
        let mut map = object(seq, "DRIVE");
        map.insert("id".into(), json!(id));
        if let Some(t) = t {
            map.insert("t".into(), json!(t));
        }
        match self {
            Drive::Strong(v) => {
                map.insert("mode".into(), json!("strong"));
                map.insert("value".into(), json!(v));
            }
            Drive::Weak(v) => {
                map.insert("mode".into(), json!("weak"));
                map.insert("value".into(), json!(v));
            }
            Drive::Release => {
                map.insert("mode".into(), json!("release"));
                map.insert("value".into(), Value::Null);
            }
            Drive::Analog(uv) => {
                map.insert("mode".into(), json!("analog"));
                map.insert("uv".into(), json!(uv.get()));
            }
            Drive::Raw(v) => {
                map.insert("value".into(), json!(v));
            }
        }
        encode_line(&Value::Object(map))
    }
}

/// Names the bridge already accepts, plus the hyphenated CLI spellings.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum FaultKind {
    None,
    StuckLow,
    StuckHigh,
    ShortGnd,
    ShortSupply,
    Open,
    Contention,
    AnalogOutOfRange,
}

impl FaultKind {
    pub fn parse(text: &str) -> Result<Self, String> {
        Ok(match text.trim().to_ascii_lowercase().replace('-', "_").as_str() {
            "none" => Self::None,
            "stuck_low" | "stuck_at_low" => Self::StuckLow,
            "stuck_high" | "stuck_at_high" => Self::StuckHigh,
            "short_gnd" | "short_to_ground" | "short_ground" => Self::ShortGnd,
            "short_supply" | "short_to_supply" => Self::ShortSupply,
            "open" | "open_circuit" => Self::Open,
            "contention" => Self::Contention,
            "analog_out_of_range" => Self::AnalogOutOfRange,
            other => return Err(format!("unknown fault {other}")),
        })
    }

    pub fn wire(self) -> &'static str {
        match self {
            Self::None => "none",
            Self::StuckLow => "stuck_low",
            Self::StuckHigh => "stuck_high",
            Self::ShortGnd => "short_gnd",
            Self::ShortSupply => "short_supply",
            Self::Open => "open",
            Self::Contention => "contention",
            Self::AnalogOutOfRange => "analog_out_of_range",
        }
    }

    pub fn line(
        self,
        seq: i64,
        id: &str,
        mv: Option<i64>,
        t: Option<i64>,
    ) -> Result<String, ProtocolError> {
        let mut map = object(seq, "FAULT");
        map.insert("id".into(), json!(id));
        map.insert("fault".into(), json!(self.wire()));
        if let Some(mv) = mv {
            map.insert("mv".into(), json!(mv));
        }
        if let Some(t) = t {
            map.insert("t".into(), json!(t));
        }
        encode_line(&Value::Object(map))
    }
}

#[derive(Clone, Debug)]
pub struct Continue {
    pub sync_seq: i64,
    pub until: Option<i64>,
}

impl Continue {
    pub fn line(&self, seq: i64) -> Result<String, ProtocolError> {
        let mut map = object(seq, "CONTINUE");
        map.insert("ref".into(), json!(self.sync_seq));
        if let Some(until) = self.until {
            map.insert("until".into(), json!(until));
        }
        encode_line(&Value::Object(map))
    }
}

pub fn sample_line(seq: i64, id: &str, t: Option<i64>) -> Result<String, ProtocolError> {
    let mut map = object(seq, "SAMPLE");
    map.insert("id".into(), json!(id));
    if let Some(t) = t {
        map.insert("t".into(), json!(t));
    }
    encode_line(&Value::Object(map))
}

pub fn reset_line(seq: i64) -> Result<String, ProtocolError> {
    encode_line(&Value::Object(object(seq, "RESET")))
}

/// A schedule the bridge's virtual timer plays, instead of one deferred
/// `DRIVE` per edge. See `docs/system/ppc/e200-sil.rst`.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Wave {
    pub shape: WaveShape,
    pub release: bool,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum WaveShape {
    Square {
        period_ns: i64,
        high_ns: i64,
        count: u64,
    },
    Sine {
        period_ns: i64,
        step_ns: i64,
        offset_uv: i64,
        amplitude_uv: i64,
        count: u64,
    },
    Triangle {
        period_ns: i64,
        step_ns: i64,
        offset_uv: i64,
        amplitude_uv: i64,
        count: u64,
    },
    Sawtooth {
        period_ns: i64,
        step_ns: i64,
        offset_uv: i64,
        amplitude_uv: i64,
        count: u64,
    },
    Ramp {
        from_uv: i64,
        to_uv: i64,
        duration_ns: i64,
        step_ns: i64,
    },
}

impl Wave {
    pub fn line(&self, seq: i64, id: &str, t: Option<i64>) -> Result<String, ProtocolError> {
        let mut map = object(seq, "WAVE");
        map.insert("id".into(), json!(id));
        map.insert("release".into(), json!(self.release));
        if let Some(t) = t {
            map.insert("t".into(), json!(t));
        }
        match &self.shape {
            WaveShape::Square {
                period_ns,
                high_ns,
                count,
            } => {
                map.insert("shape".into(), json!("square"));
                map.insert("period_ns".into(), json!(period_ns));
                map.insert("high_ns".into(), json!(high_ns));
                map.insert("count".into(), json!(count));
            }
            WaveShape::Sine {
                period_ns,
                step_ns,
                offset_uv,
                amplitude_uv,
                count,
            } => insert_periodic(&mut map, "sine", *period_ns, *step_ns, *offset_uv, *amplitude_uv, *count),
            WaveShape::Triangle {
                period_ns,
                step_ns,
                offset_uv,
                amplitude_uv,
                count,
            } => insert_periodic(
                &mut map,
                "triangle",
                *period_ns,
                *step_ns,
                *offset_uv,
                *amplitude_uv,
                *count,
            ),
            WaveShape::Sawtooth {
                period_ns,
                step_ns,
                offset_uv,
                amplitude_uv,
                count,
            } => insert_periodic(
                &mut map,
                "sawtooth",
                *period_ns,
                *step_ns,
                *offset_uv,
                *amplitude_uv,
                *count,
            ),
            WaveShape::Ramp {
                from_uv,
                to_uv,
                duration_ns,
                step_ns,
            } => {
                map.insert("shape".into(), json!("ramp"));
                map.insert("from_uv".into(), json!(from_uv));
                map.insert("to_uv".into(), json!(to_uv));
                map.insert("duration_ns".into(), json!(duration_ns));
                map.insert("step_ns".into(), json!(step_ns));
            }
        }
        encode_line(&Value::Object(map))
    }
}

fn insert_periodic(
    map: &mut serde_json::Map<String, Value>,
    shape: &str,
    period_ns: i64,
    step_ns: i64,
    offset_uv: i64,
    amplitude_uv: i64,
    count: u64,
) {
    map.insert("shape".into(), json!(shape));
    map.insert("period_ns".into(), json!(period_ns));
    map.insert("step_ns".into(), json!(step_ns));
    map.insert("offset_uv".into(), json!(offset_uv));
    map.insert("amplitude_uv".into(), json!(amplitude_uv));
    map.insert("count".into(), json!(count));
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::Frame;

    #[test]
    fn drive_and_fault_lines_parse() {
        let line = Drive::Strong(1).line(0, "net:PA3", None).unwrap();
        let frame = Frame::parse(&line).unwrap();
        assert_eq!(frame.kind, "DRIVE");
        assert_eq!(frame.str("mode"), Some("strong"));
        assert_eq!(frame.i64("value"), Some(1));

        let fault = FaultKind::parse("short-to-ground").unwrap();
        assert_eq!(fault.wire(), "short_gnd");
        let line = fault.line(4, "J1-2", None, Some(20)).unwrap();
        let frame = Frame::parse(&line).unwrap();
        assert_eq!(frame.i64("t"), Some(20));
    }
}
