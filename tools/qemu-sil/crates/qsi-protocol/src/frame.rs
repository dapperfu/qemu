// e200 fork only. Not an upstream QEMU file.

//! One JSON object per line. QEMU's codec drops a line longer than
//! [`MAX_LINE`] bytes, including the line feed.

use crate::units::Microvolts;
use serde_json::{Map, Value};
use thiserror::Error;

pub const VERSION: u32 = 2;
pub const MAX_LINE: usize = 65536;

#[derive(Debug, Error)]
pub enum ProtocolError {
    #[error("the frame is not a JSON object: {0}")]
    BadJson(#[from] serde_json::Error),
    #[error("a frame has at most {max} bytes, this one has {len}")]
    LineTooLong { len: usize, max: usize },
    #[error("{0}")]
    Invalid(String),
}

#[derive(Clone, Debug)]
pub struct Frame {
    pub v: u32,
    pub kind: String,
    pub seq: i64,
    pub t: Option<i64>,
    /// `ref` of a reply. Absent and JSON null are both `None`.
    pub request_id: Option<i64>,
    pub raw: Value,
}

impl Frame {
    pub fn parse(line: &str) -> Result<Self, ProtocolError> {
        let trimmed = line.trim_end_matches(['\r', '\n']);
        if trimmed.len() + 1 > MAX_LINE {
            return Err(ProtocolError::LineTooLong {
                len: trimmed.len() + 1,
                max: MAX_LINE,
            });
        }
        if trimmed.trim().is_empty() {
            return Err(ProtocolError::Invalid("empty frame".into()));
        }
        let raw: Value = serde_json::from_str(trimmed)?;
        let obj = raw
            .as_object()
            .ok_or_else(|| ProtocolError::Invalid("the frame is not a JSON object".into()))?;
        let v = obj
            .get("v")
            .and_then(Value::as_u64)
            .ok_or_else(|| ProtocolError::Invalid("v is not an integer".into()))? as u32;
        let kind = obj
            .get("type")
            .and_then(Value::as_str)
            .ok_or_else(|| ProtocolError::Invalid("the frame has no type".into()))?
            .to_string();
        let seq = obj
            .get("seq")
            .and_then(Value::as_i64)
            .ok_or_else(|| ProtocolError::Invalid("seq is not an integer".into()))?;
        let t = obj.get("t").and_then(Value::as_i64);
        let request_id = match obj.get("ref") {
            Some(Value::Number(n)) => n.as_i64(),
            _ => None,
        };
        Ok(Frame {
            v,
            kind,
            seq,
            t,
            request_id,
            raw,
        })
    }

    pub fn str(&self, key: &str) -> Option<&str> {
        self.raw.get(key).and_then(Value::as_str)
    }

    pub fn i64(&self, key: &str) -> Option<i64> {
        self.raw.get(key).and_then(Value::as_i64)
    }

    pub fn bool(&self, key: &str) -> Option<bool> {
        self.raw.get(key).and_then(Value::as_bool)
    }

    pub fn code(&self) -> Option<&str> {
        self.str("code")
    }

    pub fn message(&self) -> Option<&str> {
        self.str("message")
    }

    pub fn is_error(&self) -> bool {
        self.kind == "ERROR"
    }

    pub fn observe(&self) -> Option<Observe> {
        if self.kind != "OBSERVE" && self.kind != "SAMPLE_RESULT" {
            return None;
        }
        Observe::from_value(&self.raw, self.seq, self.t.unwrap_or(0))
    }
}

/// Sequence numbers carried by one wire message, in the order QEMU
/// assigned them. An `EDGE_BATCH` includes the seq of each edge before
/// the batch's own seq.
pub fn incoming_seqs(frame: &Frame) -> Vec<i64> {
    let mut seqs = Vec::new();
    if frame.kind == "EDGE_BATCH" {
        if let Some(edges) = frame.raw.get("edges").and_then(Value::as_array) {
            for edge in edges {
                if let Some(seq) = edge.get("seq").and_then(Value::as_i64) {
                    seqs.push(seq);
                }
            }
        }
    }
    seqs.push(frame.seq);
    seqs
}

/// `Ok` when `seqs` is empty or each value is one more than the previous.
pub fn check_contiguous(seqs: &[i64]) -> Result<(), (i64, i64)> {
    for pair in seqs.windows(2) {
        if pair[1] != pair[0] + 1 {
            return Err((pair[0], pair[1]));
        }
    }
    Ok(())
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct AdcReading {
    pub input: String,
    pub code: u64,
    pub bits: u32,
    pub vref_uv: i64,
    pub undefined: bool,
}

impl AdcReading {
    /// Ideal code the board writes: `uv * 2^bits / vref`, saturating.
    pub fn ideal_code(uv: i64, bits: u32, vref_uv: i64) -> u64 {
        if bits >= 63 || uv <= 0 || vref_uv <= 0 {
            return 0;
        }
        let max = (1u64 << bits) - 1;
        let code = (uv as u128) * (1u128 << bits) / (vref_uv as u128);
        u64::try_from(code).unwrap_or(max).min(max)
    }
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Observe {
    pub seq: i64,
    pub t: i64,
    pub id: String,
    pub value: String,
    pub net: Option<String>,
    pub pad: Option<String>,
    pub uv: Option<Microvolts>,
    pub direction: Option<String>,
    pub function: Option<String>,
    pub cause: Option<String>,
    pub contention: bool,
    pub fault: Option<String>,
    pub adc: Vec<AdcReading>,
}

impl Observe {
    pub fn from_value(raw: &Value, seq: i64, t: i64) -> Option<Self> {
        let id = raw.get("id")?.as_str()?.to_string();
        let value = raw.get("value")?.as_str()?.to_string();
        let adc = raw
            .get("adc")
            .and_then(Value::as_array)
            .map(|list| {
                list.iter()
                    .filter_map(|one| {
                        Some(AdcReading {
                            input: one.get("input")?.as_str()?.to_string(),
                            code: one.get("code")?.as_u64()?,
                            bits: one.get("bits")?.as_u64()? as u32,
                            vref_uv: one.get("vref_uv")?.as_i64()?,
                            undefined: one.get("undefined").and_then(Value::as_bool).unwrap_or(false),
                        })
                    })
                    .collect()
            })
            .unwrap_or_default();
        Some(Observe {
            seq,
            t: raw.get("t").and_then(Value::as_i64).unwrap_or(t),
            id,
            value,
            net: raw.get("net").and_then(Value::as_str).map(str::to_string),
            pad: raw.get("pad").and_then(Value::as_str).map(str::to_string),
            uv: match raw.get("uv") {
                Some(Value::Number(n)) => n.as_i64().map(Microvolts),
                _ => None,
            },
            direction: raw.get("direction").and_then(Value::as_str).map(str::to_string),
            function: raw.get("function").and_then(Value::as_str).map(str::to_string),
            cause: raw.get("cause").and_then(Value::as_str).map(str::to_string),
            contention: raw.get("contention").and_then(Value::as_bool).unwrap_or(false),
            fault: raw.get("fault").and_then(Value::as_str).map(str::to_string),
            adc,
        })
    }

    /// Name to show and to match a subscription: the pad when the net has one.
    pub fn pin_name(&self) -> &str {
        self.pad.as_deref().unwrap_or(self.id.as_str())
    }
}

pub fn encode_line(value: &Value) -> Result<String, ProtocolError> {
    if !value.is_object() {
        return Err(ProtocolError::Invalid("a request is a JSON object".into()));
    }
    let line = serde_json::to_string(value)?;
    if line.len() + 1 > MAX_LINE {
        return Err(ProtocolError::LineTooLong {
            len: line.len() + 1,
            max: MAX_LINE,
        });
    }
    Ok(line)
}

pub(crate) fn object(seq: i64, kind: &str) -> Map<String, Value> {
    let mut map = Map::new();
    map.insert("v".into(), Value::from(VERSION));
    map.insert("type".into(), Value::from(kind));
    map.insert("seq".into(), Value::from(seq));
    map
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn round_trip_and_null_ref() {
        let line = r#"{"v":2,"type":"ERROR","seq":3,"t":10,"ref":null,"code":"bad_json","message":"no"}"#;
        let frame = Frame::parse(line).unwrap();
        assert_eq!(frame.kind, "ERROR");
        assert_eq!(frame.request_id, None);
        assert_eq!(frame.code(), Some("bad_json"));
        assert!(frame.observe().is_none());
    }

    #[test]
    fn batch_seqs_fill_the_gap() {
        let line = r#"{"v":2,"type":"EDGE_BATCH","seq":3,"t":100,"edges":[
            {"v":2,"type":"OBSERVE","seq":1,"t":40,"id":"net:PA3","value":"high"},
            {"v":2,"type":"OBSERVE","seq":2,"t":80,"id":"net:PA3","value":"low"}
        ]}"#;
        let frame = Frame::parse(line).unwrap();
        let seqs = incoming_seqs(&frame);
        assert_eq!(seqs, vec![1, 2, 3]);
        assert!(check_contiguous(&seqs).is_ok());
        assert!(check_contiguous(&[0, 1, 3]).is_err());
    }

    #[test]
    fn ideal_adc_matches_the_board() {
        // 1.000 V into a 12-bit converter with a 3.3 V reference.
        let code = AdcReading::ideal_code(1_000_000, 12, 3_300_000);
        assert_eq!(code, 1_000_000 * 4096 / 3_300_000);
        assert!(code <= 4095);
        assert_eq!(AdcReading::ideal_code(5_000_000, 12, 3_300_000), 4095);
        assert_eq!(AdcReading::ideal_code(0, 12, 3_300_000), 0);
    }

    #[test]
    fn rejects_a_long_line() {
        let line = format!("{{\"v\":2,{}\n", "x".repeat(MAX_LINE));
        assert!(matches!(
            Frame::parse(&line),
            Err(ProtocolError::LineTooLong { .. })
        ));
    }
}
