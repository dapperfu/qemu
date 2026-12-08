// e200 fork only. Not an upstream QEMU file.

//! Unix-socket client for protocol version 2.

use crate::inventory::{Inventory, Ready, ResolveError, Resolved};
use qsi_protocol::{
    check_contiguous, hello_line, incoming_seqs, reset_line, sample_line, Continue, Drive,
    FaultKind, Frame, Hello, Observe, ProtocolError, Wave, MAX_LINE, VERSION,
};
use serde_json::Value;
use std::collections::VecDeque;
use std::path::{Path, PathBuf};
use std::time::Duration;
use thiserror::Error;
use tokio::io::{AsyncBufReadExt, AsyncWriteExt, BufReader};
use tokio::net::UnixStream;
use tracing::debug;

#[derive(Debug, Error)]
pub enum Error {
    #[error(transparent)]
    Io(#[from] std::io::Error),
    #[error(transparent)]
    Protocol(#[from] ProtocolError),
    #[error("{0}")]
    Message(String),
    #[error("QEMU closed the harness connection")]
    Closed,
    #[error("timed out waiting for the harness")]
    Timeout,
    #[error(transparent)]
    Resolve(#[from] ResolveError),
    #[error("QEMU refused the request: {code}: {message}")]
    Refused { code: String, message: String },
    #[error("capture lost sequence: expected {expected}, got {got}")]
    SequenceGap { expected: i64, got: i64 },
}

/// A digital stimulus the CLI names the way an engineer does.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum DigitalState {
    Low,
    High,
    /// External driver disconnected.
    Z,
    OpenDrainLow,
    OpenDrainRelease,
}

impl DigitalState {
    pub fn parse(text: &str) -> Result<Self, String> {
        Ok(match text.trim().to_ascii_lowercase().as_str() {
            "0" | "low" | "l" => Self::Low,
            "1" | "high" | "h" => Self::High,
            "z" | "hz" | "hi-z" | "hiz" | "release" => Self::Z,
            "open-drain-low" | "od-low" | "odl" => Self::OpenDrainLow,
            "open-drain-release" | "od-release" | "odr" => Self::OpenDrainRelease,
            other => return Err(format!("digital state is high, low, z, open-drain-low or open-drain-release, not {other}")),
        })
    }

    pub fn to_drive(self) -> Drive {
        match self {
            Self::Low | Self::OpenDrainLow => Drive::Strong(0),
            Self::High => Drive::Strong(1),
            Self::Z | Self::OpenDrainRelease => Drive::Release,
        }
    }
}

#[derive(Clone, Debug)]
pub enum Event {
    Observe(Observe),
    Sync {
        seq: i64,
        t: i64,
        boundary: i64,
        events: u64,
        stopped: Option<String>,
    },
    Diag {
        seq: i64,
        t: i64,
        code: String,
        message: String,
        raw: Value,
    },
    ResetDone {
        seq: i64,
        t: i64,
        cause: String,
        signals: Vec<Observe>,
    },
    Other(Frame),
}

pub struct Client {
    write: tokio::net::unix::OwnedWriteHalf,
    read: BufReader<tokio::net::unix::OwnedReadHalf>,
    seq: i64,
    last_in: Option<i64>,
    pending: VecDeque<Frame>,
    path: PathBuf,
    timeout: Duration,
    inventory: Option<Inventory>,
    sync: Option<Event>,
}

impl Client {
    pub async fn connect(path: impl AsRef<Path>) -> Result<Self, Error> {
        Self::connect_timeout(path, Duration::from_secs(5), Duration::from_secs(30)).await
    }

    pub async fn connect_timeout(
        path: impl AsRef<Path>,
        connect: Duration,
        timeout: Duration,
    ) -> Result<Self, Error> {
        let path = path.as_ref().to_path_buf();
        let deadline = tokio::time::Instant::now() + connect;
        let stream = loop {
            match UnixStream::connect(&path).await {
                Ok(s) => break s,
                Err(e) if tokio::time::Instant::now() < deadline => {
                    debug!(error = %e, "waiting for harness socket");
                    tokio::time::sleep(Duration::from_millis(50)).await;
                }
                Err(e) => return Err(e.into()),
            }
        };
        let (read, write) = stream.into_split();
        Ok(Self {
            write,
            read: BufReader::with_capacity(MAX_LINE, read),
            seq: 0,
            last_in: None,
            pending: VecDeque::new(),
            path,
            timeout,
            inventory: None,
            sync: None,
        })
    }

    pub fn path(&self) -> &Path {
        &self.path
    }

    pub fn inventory(&self) -> Option<&Inventory> {
        self.inventory.as_ref()
    }

    pub fn ready(&self) -> Option<&Ready> {
        self.inventory.as_ref().map(|i| &i.ready)
    }

    pub fn last_sync(&self) -> Option<&Event> {
        self.sync.as_ref()
    }

    pub async fn hello(&mut self, hello: Hello) -> Result<&Inventory, Error> {
        let seq = self.next_seq();
        let reply = self.request_raw(&hello_line(seq, &hello)?).await?;
        if reply.kind != "READY" {
            return Err(Error::Message(format!("expected READY, got {}", reply.kind)));
        }
        if reply.v != VERSION {
            return Err(Error::Message(format!(
                "QEMU speaks protocol {}, this client speaks {VERSION}",
                reply.v
            )));
        }
        let ready = Ready::from_value(&reply.raw)?;
        self.inventory = Some(Inventory::from_ready(ready));
        if self.inventory.as_ref().unwrap().ready.mode == "lockstep" {
            let sync = self.wait_sync().await?;
            self.sync = Some(sync);
        }
        Ok(self.inventory.as_ref().unwrap())
    }

    pub async fn discover(&mut self) -> Result<&Inventory, Error> {
        if self.inventory.is_none() {
            self.hello(Hello::default()).await?;
        }
        Ok(self.inventory.as_ref().unwrap())
    }

    pub fn resolve(&self, name: &str) -> Result<Resolved, Error> {
        let inv = self
            .inventory
            .as_ref()
            .ok_or_else(|| Error::Message("say HELLO before resolving pins".into()))?;
        Ok(inv.resolve(name)?)
    }

    pub async fn drive(
        &mut self,
        id: &str,
        drive: Drive,
        t: Option<i64>,
    ) -> Result<Frame, Error> {
        let seq = self.next_seq();
        self.request_raw(&drive.line(seq, id, t)?).await
    }

    pub async fn set_digital(
        &mut self,
        name: &str,
        state: DigitalState,
        t: Option<i64>,
    ) -> Result<Frame, Error> {
        let resolved = self.resolve(name)?;
        if !resolved.drivable {
            return Err(Error::Message(format!(
                "{} is not driven at the board boundary",
                resolved.id
            )));
        }
        self.drive(&resolved.id, state.to_drive(), t).await
    }

    pub async fn set_many(
        &mut self,
        pairs: &[(String, DigitalState)],
        t: Option<i64>,
    ) -> Result<Vec<Frame>, Error> {
        let mut out = Vec::with_capacity(pairs.len());
        for (name, state) in pairs {
            out.push(self.set_digital(name, *state, t).await?);
        }
        Ok(out)
    }

    pub async fn release(&mut self, name: &str, t: Option<i64>) -> Result<Frame, Error> {
        self.set_digital(name, DigitalState::Z, t).await
    }

    pub async fn set_voltage(
        &mut self,
        name: &str,
        uv: qsi_protocol::Microvolts,
        t: Option<i64>,
    ) -> Result<Frame, Error> {
        let resolved = self.resolve(name)?;
        if !resolved.drivable {
            return Err(Error::Message(format!(
                "{} is not driven at the board boundary",
                resolved.id
            )));
        }
        if let Some(ready) = self.ready() {
            let max = ready.io_uv();
            if uv.get() < 0 || uv.get() > max {
                return Err(Error::Message(format!(
                    "{} uV is outside 0 to {max} uV, the I/O supply",
                    uv.get()
                )));
            }
        }
        self.drive(&resolved.id, Drive::Analog(uv), t).await
    }

    pub async fn sample(&mut self, name: &str) -> Result<Observe, Error> {
        let resolved = self.resolve(name)?;
        let seq = self.next_seq();
        let reply = self
            .request_raw(&sample_line(seq, &resolved.id, None)?)
            .await?;
        if reply.kind != "SAMPLE_RESULT" {
            return Err(Error::Message(format!(
                "expected SAMPLE_RESULT, got {}",
                reply.kind
            )));
        }
        reply
            .observe()
            .ok_or_else(|| Error::Message("SAMPLE_RESULT has no value".into()))
    }

    pub async fn fault(
        &mut self,
        name: &str,
        kind: FaultKind,
        mv: Option<i64>,
        t: Option<i64>,
    ) -> Result<Frame, Error> {
        let resolved = self.resolve(name)?;
        let seq = self.next_seq();
        self.request_raw(&kind.line(seq, &resolved.id, mv, t)?)
            .await
    }

    pub async fn wave(&mut self, name: &str, wave: &Wave, t: Option<i64>) -> Result<Frame, Error> {
        let resolved = self.resolve(name)?;
        if !resolved.drivable {
            return Err(Error::Message(format!(
                "{} is not driven at the board boundary",
                resolved.id
            )));
        }
        let seq = self.next_seq();
        self.request_raw(&wave.line(seq, &resolved.id, t)?)
            .await
    }

    pub async fn reset_plant(&mut self) -> Result<Frame, Error> {
        let seq = self.next_seq();
        self.request_raw(&reset_line(seq)?).await
    }

    pub async fn step(&mut self, until: Option<i64>) -> Result<Event, Error> {
        let sync_seq = match &self.sync {
            Some(Event::Sync { seq, .. }) => *seq,
            _ => return Err(Error::Message("no SYNC to CONTINUE".into())),
        };
        let seq = self.next_seq();
        let line = Continue { sync_seq, until }.line(seq)?;
        self.send_raw(&line).await?;
        let sync = self.wait_sync().await?;
        self.sync = Some(sync.clone());
        Ok(sync)
    }

    pub async fn wait_sync(&mut self) -> Result<Event, Error> {
        loop {
            let frame = self.recv().await?;
            match classify(&frame) {
                Event::Sync { .. } => return Ok(classify(&frame)),
                Event::Other(f) if f.is_error() => {
                    return Err(Error::Refused {
                        code: f.code().unwrap_or("error").into(),
                        message: f.message().unwrap_or("").into(),
                    });
                }
                other => self.pending_event(other),
            }
        }
    }

    /// Next harness event. Sequence gaps are reported as errors.
    pub async fn next_event(&mut self) -> Result<Event, Error> {
        if let Some(frame) = self.pending.pop_front() {
            return Ok(classify(&frame));
        }
        Ok(classify(&self.recv().await?))
    }

    pub fn drain_pending(&mut self) -> Vec<Event> {
        self.pending.drain(..).map(|f| classify(&f)).collect()
    }

    fn pending_event(&mut self, event: Event) {
        // Keep unclassified frames for the next caller; OBSERVE during a
        // request already went through request_raw's skip path.
        if let Event::Other(frame) = event {
            self.pending.push_back(frame);
        } else if let Event::Observe(obs) = event {
            let mut map = serde_json::Map::new();
            map.insert("v".into(), Value::from(VERSION));
            map.insert("type".into(), Value::from("OBSERVE"));
            map.insert("seq".into(), Value::from(obs.seq));
            map.insert("t".into(), Value::from(obs.t));
            map.insert("id".into(), Value::from(obs.id.clone()));
            map.insert("value".into(), Value::from(obs.value.clone()));
            self.pending.push_back(Frame {
                v: VERSION,
                kind: "OBSERVE".into(),
                seq: obs.seq,
                t: Some(obs.t),
                request_id: None,
                raw: Value::Object(map),
            });
        }
    }

    async fn request_raw(&mut self, line: &str) -> Result<Frame, Error> {
        let seq = self.seq - 1;
        self.send_raw(line).await?;
        loop {
            let frame = self.recv().await?;
            if frame.request_id == Some(seq) {
                if frame.is_error() {
                    return Err(Error::Refused {
                        code: frame.code().unwrap_or("error").into(),
                        message: frame.message().unwrap_or("").into(),
                    });
                }
                return Ok(frame);
            }
            self.pending.push_back(frame);
        }
    }

    async fn send_raw(&mut self, line: &str) -> Result<(), Error> {
        debug!(%line, "sil out");
        self.write.write_all(line.as_bytes()).await?;
        self.write.write_all(b"\n").await?;
        self.write.flush().await?;
        Ok(())
    }

    async fn recv(&mut self) -> Result<Frame, Error> {
        let mut line = String::new();
        let n = tokio::time::timeout(self.timeout, self.read.read_line(&mut line))
            .await
            .map_err(|_| Error::Timeout)??;
        if n == 0 {
            return Err(Error::Closed);
        }
        debug!(%line, "sil in");
        let frame = Frame::parse(&line)?;
        for seq in incoming_seqs(&frame) {
            if let Some(prev) = self.last_in {
                if seq != prev + 1 {
                    return Err(Error::SequenceGap {
                        expected: prev + 1,
                        got: seq,
                    });
                }
            }
            self.last_in = Some(seq);
        }
        let _ = check_contiguous(&incoming_seqs(&frame));
        Ok(frame)
    }

    fn next_seq(&mut self) -> i64 {
        let seq = self.seq;
        self.seq += 1;
        seq
    }
}

fn classify(frame: &Frame) -> Event {
    match frame.kind.as_str() {
        "OBSERVE" | "SAMPLE_RESULT" => {
            if let Some(obs) = frame.observe() {
                return Event::Observe(obs);
            }
        }
        "EDGE_BATCH" => {
            // Expand later if a caller wants edges; surface as Other for now
            // so capture code can walk raw["edges"].
        }
        "SYNC" => {
            return Event::Sync {
                seq: frame.seq,
                t: frame.t.unwrap_or(0),
                boundary: frame.i64("boundary").unwrap_or(0),
                events: frame.i64("events").unwrap_or(0) as u64,
                stopped: frame.str("stopped").map(str::to_string),
            };
        }
        "DIAG" => {
            return Event::Diag {
                seq: frame.seq,
                t: frame.t.unwrap_or(0),
                code: frame.code().unwrap_or("").into(),
                message: frame.message().unwrap_or("").into(),
                raw: frame.raw.clone(),
            };
        }
        "RESET_DONE" => {
            let signals = frame
                .raw
                .get("signals")
                .and_then(Value::as_array)
                .map(|list| {
                    list.iter()
                        .filter_map(|v| Observe::from_value(v, frame.seq, frame.t.unwrap_or(0)))
                        .collect()
                })
                .unwrap_or_default();
            return Event::ResetDone {
                seq: frame.seq,
                t: frame.t.unwrap_or(0),
                cause: frame.str("cause").unwrap_or("").into(),
                signals,
            };
        }
        _ => {}
    }
    Event::Other(frame.clone())
}
