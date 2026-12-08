// e200 fork only. Not an upstream QEMU file.

use crate::assert::{evaluate, AssertionResult, Outcome};
use qsi_capture::{measure_channel, CaptureEvent};
use qsi_client::{Client, DigitalState, Event, Hello};
use qsi_protocol::{parse_duration_ns, Drive, FaultKind, Microvolts};
use serde::Deserialize;
use std::collections::BTreeMap;
use std::path::{Path, PathBuf};
use thiserror::Error;

#[derive(Debug, Error)]
pub enum ScenarioError {
    #[error(transparent)]
    Io(#[from] std::io::Error),
    #[error(transparent)]
    Yaml(#[from] serde_yaml::Error),
    #[error(transparent)]
    Client(#[from] qsi_client::Error),
    #[error("{0}")]
    Invalid(String),
}

#[derive(Clone, Debug, Deserialize)]
pub struct Scenario {
    pub version: u32,
    pub name: String,
    #[serde(default = "default_timebase")]
    pub timebase: String,
    pub duration: String,
    #[serde(default)]
    pub quantum: Option<String>,
    #[serde(default)]
    pub aliases: BTreeMap<String, String>,
    #[serde(default)]
    pub capture: CaptureCfg,
    #[serde(default)]
    pub stimuli: Vec<Stimulus>,
    #[serde(default)]
    pub assertions: Vec<AssertionCfg>,
}

fn default_timebase() -> String {
    "simulation".into()
}

#[derive(Clone, Debug, Default, Deserialize)]
pub struct CaptureCfg {
    #[serde(default)]
    pub pins: Vec<String>,
    #[serde(default)]
    pub output: Option<String>,
}

#[derive(Clone, Debug, Deserialize)]
pub struct Stimulus {
    pub at: String,
    pub pin: String,
    #[serde(default)]
    pub value: Option<String>,
    #[serde(default)]
    pub voltage: Option<String>,
    #[serde(default)]
    pub fault: Option<String>,
}

#[derive(Clone, Debug, Deserialize)]
pub struct AssertionCfg {
    #[serde(rename = "type")]
    pub kind: String,
    pub pin: String,
    #[serde(default)]
    pub expected: Option<String>,
    #[serde(default)]
    pub window: Option<Window>,
    #[serde(default)]
    pub minimum: Option<String>,
    #[serde(default)]
    pub maximum: Option<String>,
}

#[derive(Clone, Debug, Deserialize)]
pub struct Window {
    pub start: String,
    pub end: String,
}

#[derive(Clone, Debug)]
pub struct ScenarioReport {
    pub name: String,
    pub outcome: Outcome,
    pub assertions: Vec<AssertionResult>,
    pub events: Vec<CaptureEvent>,
    pub capture_path: Option<PathBuf>,
}

pub fn load_scenario(path: impl AsRef<Path>) -> Result<Scenario, ScenarioError> {
    let text = std::fs::read_to_string(path)?;
    let sc: Scenario = serde_yaml::from_str(&text)?;
    if sc.version != 1 {
        return Err(ScenarioError::Invalid(format!(
            "scenario version {} is not supported",
            sc.version
        )));
    }
    if sc.timebase != "simulation" {
        return Err(ScenarioError::Invalid(
            "only timebase: simulation is supported".into(),
        ));
    }
    validate(&sc)?;
    Ok(sc)
}

fn validate(sc: &Scenario) -> Result<(), ScenarioError> {
    parse_duration_ns(&sc.duration).map_err(ScenarioError::Invalid)?;
    for s in &sc.stimuli {
        parse_duration_ns(&s.at).map_err(ScenarioError::Invalid)?;
        if s.value.is_none() && s.voltage.is_none() && s.fault.is_none() {
            return Err(ScenarioError::Invalid(format!(
                "stimulus at {} for {} has no value, voltage or fault",
                s.at, s.pin
            )));
        }
    }
    for a in &sc.assertions {
        if let Some(w) = &a.window {
            parse_duration_ns(&w.start).map_err(ScenarioError::Invalid)?;
            parse_duration_ns(&w.end).map_err(ScenarioError::Invalid)?;
        }
    }
    Ok(())
}

fn alias<'a>(sc: &'a Scenario, name: &'a str) -> &'a str {
    sc.aliases.get(name).map(String::as_str).unwrap_or(name)
}

pub async fn run_scenario(
    client: &mut Client,
    sc: &Scenario,
    out_dir: Option<&Path>,
) -> Result<ScenarioReport, ScenarioError> {
    let duration = parse_duration_ns(&sc.duration).map_err(ScenarioError::Invalid)?;
    let quantum = sc
        .quantum
        .as_deref()
        .map(parse_duration_ns)
        .transpose()
        .map_err(ScenarioError::Invalid)?
        .unwrap_or(1_000_000);

    client
        .hello(Hello {
            map_hash: None,
            ..Hello::lockstep(quantum)
        })
        .await?;

    let t0 = match client.last_sync() {
        Some(Event::Sync { t, .. }) => *t,
        _ => 0,
    };
    let until = t0 + duration;

    let mut stimuli: Vec<(i64, &Stimulus)> = sc
        .stimuli
        .iter()
        .map(|s| {
            let at = parse_duration_ns(&s.at).unwrap();
            (t0 + at, s)
        })
        .collect();
    stimuli.sort_by_key(|(t, _)| *t);

    let watch: Vec<String> = sc
        .capture
        .pins
        .iter()
        .map(|p| alias(sc, p).to_string())
        .collect();
    let mut events: Vec<CaptureEvent> = Vec::new();
    let mut si = 0usize;

    while match client.last_sync() {
        Some(Event::Sync { t, .. }) => *t < until,
        _ => false,
    } {
        let now = match client.last_sync() {
            Some(Event::Sync { t, .. }) => *t,
            _ => break,
        };
        let nxt = (now + quantum).min(until);
        while si < stimuli.len() && stimuli[si].0 < nxt {
            let (t, s) = stimuli[si];
            apply_stimulus(client, sc, s, if t <= now { None } else { Some(t) }).await?;
            si += 1;
        }
        let sync = client.step(Some(nxt)).await?;
        for ev in client.drain_pending() {
            if let Event::Observe(o) = ev {
                if watch.is_empty()
                    || watch.iter().any(|w| {
                        o.pin_name() == w
                            || o.id == *w
                            || o.pad.as_deref() == Some(w)
                            || o.net.as_deref() == Some(w)
                    })
                {
                    events.push(CaptureEvent::from_observe(o));
                }
            }
        }
        let _ = sync;
    }

    // Apply any remaining stimuli that land exactly at the end.
    while si < stimuli.len() {
        let (t, s) = stimuli[si];
        if t > until {
            break;
        }
        apply_stimulus(client, sc, s, None).await?;
        si += 1;
    }

    let results = evaluate(sc, &events, t0);
    let outcome = if results.iter().any(|r| r.outcome == Outcome::Fail) {
        Outcome::Fail
    } else if results.iter().any(|r| r.outcome == Outcome::Inconclusive) {
        Outcome::Inconclusive
    } else {
        Outcome::Pass
    };

    let capture_path = if let Some(name) = &sc.capture.output {
        let path = out_dir.unwrap_or_else(|| Path::new(".")).join(name);
        if let Some(parent) = path.parent() {
            std::fs::create_dir_all(parent)?;
        }
        if path.extension().and_then(|e| e.to_str()) == Some("vcd") {
            qsi_capture::write_vcd(&path, &events, &qsi_capture::VcdOptions::default())
                .map_err(|e| ScenarioError::Invalid(e.to_string()))?;
        } else if path.extension().and_then(|e| e.to_str()) == Some("csv") {
            qsi_capture::write_event_csv(&path, &events)
                .map_err(|e| ScenarioError::Invalid(e.to_string()))?;
        } else {
            let mut w = qsi_capture::JsonlWriter::create(&path)
                .map_err(|e| ScenarioError::Invalid(e.to_string()))?;
            for ev in &events {
                w.write_event(ev)
                    .map_err(|e| ScenarioError::Invalid(e.to_string()))?;
            }
            w.flush()
                .map_err(|e| ScenarioError::Invalid(e.to_string()))?;
        }
        Some(path)
    } else {
        None
    };

    // Keep measure_channel linked for assertion helpers.
    let _ = watch.iter().map(|p| measure_channel(&events, p)).count();

    Ok(ScenarioReport {
        name: sc.name.clone(),
        outcome,
        assertions: results,
        events,
        capture_path,
    })
}

async fn apply_stimulus(
    client: &mut Client,
    sc: &Scenario,
    s: &Stimulus,
    t: Option<i64>,
) -> Result<(), ScenarioError> {
    let pin = alias(sc, &s.pin);
    if let Some(fault) = &s.fault {
        let kind = FaultKind::parse(fault).map_err(ScenarioError::Invalid)?;
        client.fault(pin, kind, None, t).await?;
        return Ok(());
    }
    if let Some(v) = &s.voltage {
        let uv = Microvolts::parse(v).map_err(ScenarioError::Invalid)?;
        client.set_voltage(pin, uv, t).await?;
        return Ok(());
    }
    if let Some(v) = &s.value {
        if let Ok(state) = DigitalState::parse(v) {
            client.set_digital(pin, state, t).await?;
        } else if let Ok(n) = v.parse::<i64>() {
            let resolved = client.resolve(pin)?;
            client.drive(&resolved.id, Drive::Raw(n), t).await?;
        } else {
            return Err(ScenarioError::Invalid(format!("bad stimulus value {v}")));
        }
    }
    Ok(())
}
