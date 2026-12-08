// e200 fork only. Not an upstream QEMU file.

//! Names the bridge reported in `READY`. There is no pin database here:
//! a name that `READY` does not mention does not resolve.

use qsi_protocol::ProtocolError;
use serde::Deserialize;
use serde_json::Value;
use std::collections::BTreeMap;

#[derive(Clone, Debug, Deserialize)]
pub struct Ready {
    pub session: String,
    pub soc: String,
    #[serde(default)]
    pub machine: String,
    pub board: String,
    pub rev: String,
    pub source: String,
    pub map_hash: String,
    pub codec: String,
    pub mode: String,
    pub quantum_ns: i64,
    pub strict: bool,
    pub observe: String,
    pub timebase: Timebase,
    pub io_mv: i64,
    pub max_line: u64,
    pub max_deferred: u32,
    #[serde(default)]
    pub features: Vec<String>,
    #[serde(default)]
    pub unsupported: Vec<Unsupported>,
    #[serde(default)]
    pub conns: Vec<Conn>,
    #[serde(default)]
    pub nets: Vec<String>,
    #[serde(default)]
    pub parts: Vec<Part>,
    /// Package pins. Empty when this QEMU does not send them yet.
    #[serde(default)]
    pub pads: Vec<Pad>,
    /// Absent on a bridge that only releases on disconnect.
    #[serde(default)]
    pub on_disconnect: Option<String>,
}

impl Ready {
    pub fn from_value(value: &Value) -> Result<Self, ProtocolError> {
        serde_json::from_value(value.clone()).map_err(ProtocolError::from)
    }

    pub fn has_feature(&self, name: &str) -> bool {
        self.features.iter().any(|f| f == name)
    }

    pub fn io_uv(&self) -> i64 {
        self.io_mv.saturating_mul(1000)
    }
}

#[derive(Clone, Debug, Deserialize)]
pub struct Timebase {
    pub unit: String,
    pub clock: String,
    pub icount: bool,
    #[serde(default)]
    pub ns_per_insn: Option<i64>,
}

#[derive(Clone, Debug, Deserialize)]
pub struct Unsupported {
    #[serde(rename = "type")]
    pub kind: String,
    pub reason: String,
}

#[derive(Clone, Debug, Deserialize)]
pub struct Conn {
    pub id: String,
    pub role: String,
    #[serde(default)]
    pub net: Option<String>,
}

#[derive(Clone, Debug, Deserialize)]
pub struct Part {
    pub id: String,
    pub kind: String,
    pub net: String,
    #[serde(default)]
    pub color: Option<String>,
}

#[derive(Clone, Debug, Deserialize)]
pub struct Pad {
    pub pad: String,
    pub net: String,
    #[serde(default)]
    pub lqfp: Option<u16>,
    #[serde(default)]
    pub ball: Option<String>,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Endpoint {
    Net,
    Connector,
    Pad,
    Part,
    Led,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Resolved {
    /// Protocol `id` for `DRIVE`, `SAMPLE`, `FAULT` and `WAVE`.
    pub id: String,
    pub net: Option<String>,
    pub pad: Option<String>,
    pub lqfp: Option<u16>,
    pub ball: Option<String>,
    pub kind: Endpoint,
    pub drivable: bool,
}

#[derive(Clone, Debug)]
pub struct Inventory {
    pub ready: Ready,
}

#[derive(Debug)]
pub struct ResolveError {
    pub name: String,
    pub reason: String,
}

impl std::fmt::Display for ResolveError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(f, "{}: {}", self.name, self.reason)
    }
}

impl std::error::Error for ResolveError {}

impl Inventory {
    pub fn from_ready(ready: Ready) -> Self {
        Self { ready }
    }

    pub fn pin(&self, name: &str) -> Result<Resolved, ResolveError> {
        self.resolve(name)
    }

    pub fn resolve(&self, name: &str) -> Result<Resolved, ResolveError> {
        let name = name.trim();
        if name.is_empty() {
            return Err(ResolveError {
                name: name.into(),
                reason: "empty pin name".into(),
            });
        }
        if let Some(rest) = name.strip_prefix("net:") {
            return self.by_net(name, rest);
        }
        if let Some(rest) = name.strip_prefix("pad:") {
            return self.by_pad(name, rest);
        }
        if let Some(rest) = name.strip_prefix("pin:") {
            let n: u16 = rest.parse().map_err(|_| ResolveError {
                name: name.into(),
                reason: "pin:N needs the LQFP number from READY".into(),
            })?;
            return self.by_lqfp(name, n);
        }
        if let Some(rest) = name.strip_prefix("ball:") {
            return self.by_ball(name, rest);
        }
        if let Some(rest) = name.strip_prefix("part:") {
            return self.by_part(name, rest);
        }
        if let Some(rest) = name.strip_prefix("led:") {
            return self.by_led(name, rest);
        }

        let mut hits: Vec<Resolved> = Vec::new();
        if self.ready.nets.iter().any(|n| n == name) {
            hits.push(self.net_resolved(name));
        }
        if let Some(c) = self.ready.conns.iter().find(|c| c.id == name) {
            hits.push(self.conn_resolved(c));
        }
        hits.extend(self.pads_named(name).into_iter().map(|p| self.pad_resolved(p)));
        if let Some(p) = self.ready.parts.iter().find(|p| part_short(&p.id) == name) {
            hits.push(self.part_resolved(p));
        }
        // A pad named like its net (PA3) is one endpoint, not two.
        hits.dedup_by(|a, b| a.id == b.id && a.net == b.net);
        match hits.len() {
            0 => Err(ResolveError {
                name: name.into(),
                reason: format!(
                    "no signal \"{name}\" on {} Rev. {}",
                    self.ready.board, self.ready.rev
                ),
            }),
            1 => Ok(hits.pop().unwrap()),
            _ => Err(ResolveError {
                name: name.into(),
                reason: format!(
                    "ambiguous; matches {}",
                    hits.iter().map(|h| h.id.as_str()).collect::<Vec<_>>().join(", ")
                ),
            }),
        }
    }

    /// Pads, one line each, for `pin list`.
    pub fn list_lines(&self) -> Vec<String> {
        let mut lines = Vec::new();
        if !self.ready.pads.is_empty() {
            for pad in &self.ready.pads {
                let lqfp = pad
                    .lqfp
                    .map(|n| format!(" lqfp {n}"))
                    .unwrap_or_default();
                let ball = pad
                    .ball
                    .as_ref()
                    .map(|b| format!(" ball {b}"))
                    .unwrap_or_default();
                let conns = self.conns_on(&pad.net);
                lines.push(format!(
                    "{:<8} net {:<16}{}{}{}",
                    pad.pad,
                    pad.net,
                    lqfp,
                    ball,
                    if conns.is_empty() {
                        String::new()
                    } else {
                        format!(" conns {conns}")
                    }
                ));
            }
        } else {
            for net in &self.ready.nets {
                lines.push(format!("net {net}"));
            }
        }
        lines
    }

    fn conns_on(&self, net: &str) -> String {
        self.ready
            .conns
            .iter()
            .filter(|c| c.net.as_deref() == Some(net) && c.role == "signal")
            .map(|c| c.id.as_str())
            .collect::<Vec<_>>()
            .join(",")
    }

    fn by_net(&self, original: &str, net: &str) -> Result<Resolved, ResolveError> {
        if !self.ready.nets.iter().any(|n| n == net) {
            return Err(missing(original, &self.ready));
        }
        Ok(self.net_resolved(net))
    }

    fn pads_named(&self, pad: &str) -> Vec<&Pad> {
        self.ready.pads.iter().filter(|p| p.pad == pad).collect()
    }

    fn by_pad(&self, original: &str, pad: &str) -> Result<Resolved, ResolveError> {
        let hits = self.pads_named(pad);
        if hits.is_empty() {
            // A net named like the pad still works when READY has no pad table.
            if self.ready.pads.is_empty() && self.ready.nets.iter().any(|n| n == pad) {
                return Ok(self.net_resolved(pad));
            }
            return Err(missing(original, &self.ready));
        }
        if hits.len() != 1 {
            return Err(ambiguous(original, hits.len()));
        }
        Ok(self.pad_resolved(hits[0]))
    }

    fn by_lqfp(&self, original: &str, n: u16) -> Result<Resolved, ResolveError> {
        if self.ready.pads.is_empty() {
            return Err(ResolveError {
                name: original.into(),
                reason: "READY has no package pins; this QEMU did not send pads".into(),
            });
        }
        let hits: Vec<&Pad> = self.ready.pads.iter().filter(|p| p.lqfp == Some(n)).collect();
        match hits.len() {
            0 => Err(ResolveError {
                name: original.into(),
                reason: format!("no pad has LQFP pin {n}"),
            }),
            1 => Ok(self.pad_resolved(hits[0])),
            _ => Err(ambiguous(original, hits.len())),
        }
    }

    fn by_ball(&self, original: &str, ball: &str) -> Result<Resolved, ResolveError> {
        let hits: Vec<&Pad> = self
            .ready
            .pads
            .iter()
            .filter(|p| p.ball.as_deref() == Some(ball))
            .collect();
        match hits.len() {
            0 => Err(missing(original, &self.ready)),
            1 => Ok(self.pad_resolved(hits[0])),
            _ => Err(ambiguous(original, hits.len())),
        }
    }

    fn by_part(&self, original: &str, name: &str) -> Result<Resolved, ResolveError> {
        let id = if original.starts_with("part:") {
            original.to_string()
        } else {
            format!("part:{name}")
        };
        match self.ready.parts.iter().find(|p| p.id == id || part_short(&p.id) == name) {
            Some(p) => Ok(self.part_resolved(p)),
            None => Err(missing(original, &self.ready)),
        }
    }

    fn by_led(&self, original: &str, name: &str) -> Result<Resolved, ResolveError> {
        let id = if original.starts_with("led:") {
            original.to_string()
        } else {
            format!("led:{name}")
        };
        match self.ready.parts.iter().find(|p| p.kind == "led" && p.id == id) {
            Some(p) => Ok(Resolved {
                id: p.id.clone(),
                net: Some(p.net.clone()),
                pad: None,
                lqfp: None,
                ball: None,
                kind: Endpoint::Led,
                drivable: false,
            }),
            None => Err(missing(original, &self.ready)),
        }
    }

    fn net_resolved(&self, net: &str) -> Resolved {
        let pad = self.ready.pads.iter().find(|p| p.net == net);
        Resolved {
            id: format!("net:{net}"),
            net: Some(net.to_string()),
            pad: pad.map(|p| p.pad.clone()),
            lqfp: pad.and_then(|p| p.lqfp),
            ball: pad.and_then(|p| p.ball.clone()),
            kind: Endpoint::Net,
            drivable: true,
        }
    }

    fn pad_resolved(&self, pad: &Pad) -> Resolved {
        Resolved {
            id: format!("net:{}", pad.net),
            net: Some(pad.net.clone()),
            pad: Some(pad.pad.clone()),
            lqfp: pad.lqfp,
            ball: pad.ball.clone(),
            kind: Endpoint::Pad,
            drivable: true,
        }
    }

    fn conn_resolved(&self, c: &Conn) -> Resolved {
        Resolved {
            id: c.id.clone(),
            net: c.net.clone(),
            pad: None,
            lqfp: None,
            ball: None,
            kind: Endpoint::Connector,
            drivable: c.role == "signal",
        }
    }

    fn part_resolved(&self, p: &Part) -> Resolved {
        let led = p.kind == "led";
        Resolved {
            id: p.id.clone(),
            net: Some(p.net.clone()),
            pad: None,
            lqfp: None,
            ball: None,
            kind: if led { Endpoint::Led } else { Endpoint::Part },
            drivable: !led,
        }
    }
}

fn part_short(id: &str) -> &str {
    id.strip_prefix("part:").unwrap_or(id)
}

fn missing(name: &str, ready: &Ready) -> ResolveError {
    ResolveError {
        name: name.into(),
        reason: format!("no signal \"{name}\" on {} Rev. {}", ready.board, ready.rev),
    }
}

fn ambiguous(name: &str, n: usize) -> ResolveError {
    ResolveError {
        name: name.into(),
        reason: format!("ambiguous; {n} signals match"),
    }
}

/// Last vref reported for a net, from `SAMPLE` adc entries the caller kept.
#[derive(Clone, Debug, Default)]
pub struct VrefMap {
    by_net: BTreeMap<String, i64>,
}

impl VrefMap {
    pub fn note(&mut self, net: &str, vref_uv: i64) {
        self.by_net.insert(net.to_string(), vref_uv);
    }

    pub fn get(&self, net: &str) -> Option<i64> {
        self.by_net.get(net).copied()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn sample() -> Inventory {
        let ready: Ready = serde_json::from_value(serde_json::json!({
            "session": "s",
            "soc": "MPC5744P",
            "machine": "devkit-mpc5744p",
            "board": "DEVKIT-MPC5744P",
            "rev": "E1",
            "source": "schematic",
            "map_hash": "abcd",
            "codec": "json-lines",
            "mode": "free",
            "quantum_ns": 1000000,
            "strict": false,
            "observe": "events",
            "timebase": {"unit": "ns", "clock": "virtual", "icount": false},
            "io_mv": 3300,
            "max_line": 65536,
            "max_deferred": 4096,
            "features": ["drive", "wave"],
            "conns": [
                {"id": "J1-2", "role": "signal", "net": "PA3"},
                {"id": "J3-7", "role": "power", "net": "VDD"}
            ],
            "nets": ["PA3", "PB3", "VDD"],
            "parts": [
                {"id": "part:SW1", "kind": "button", "net": "PF12"},
                {"id": "led:D7-red", "kind": "led", "net": "PC11", "color": "red"}
            ],
            "pads": [
                {"pad": "PA3", "net": "PA3", "lqfp": 92, "ball": "G15"},
                {"pad": "PB3", "net": "PB3", "lqfp": 116, "ball": "B12"}
            ],
            "on_disconnect": "release"
        }))
        .unwrap();
        Inventory::from_ready(ready)
    }

    #[test]
    fn resolves_pad_connector_and_package_pin() {
        let inv = sample();
        let pa3 = inv.pin("PA3").unwrap();
        assert_eq!(pa3.id, "net:PA3");
        assert!(pa3.drivable);
        assert_eq!(inv.pin("pin:92").unwrap().pad.as_deref(), Some("PA3"));
        assert_eq!(inv.pin("ball:B12").unwrap().net.as_deref(), Some("PB3"));
        assert_eq!(inv.pin("J1-2").unwrap().id, "J1-2");
        assert!(!inv.pin("J3-7").unwrap().drivable);
        assert!(!inv.pin("led:D7-red").unwrap().drivable);
        assert!(inv.pin("part:SW1").unwrap().drivable);
        assert!(inv.pin("nope").is_err());
    }
}
