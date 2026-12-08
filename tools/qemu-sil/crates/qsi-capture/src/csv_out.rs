// e200 fork only. Not an upstream QEMU file.

use crate::{CaptureError, CaptureEvent};
use std::collections::{BTreeMap, BTreeSet};
use std::fs::File;
use std::io::{BufWriter, Write};
use std::path::Path;

pub fn write_event_csv(path: impl AsRef<Path>, events: &[CaptureEvent]) -> Result<(), CaptureError> {
    let mut w = csv::Writer::from_path(path)?;
    w.write_record(["simulation_time_ns", "pin", "signal_type", "value", "unit"])?;
    for ev in events {
        let o = &ev.observe;
        if let Some(uv) = o.uv {
            w.write_record([
                o.t.to_string(),
                o.pin_name().to_string(),
                "analog".into(),
                uv.get().to_string(),
                "uV".into(),
            ])?;
        } else {
            let logic = match o.value.as_str() {
                "high" | "1" | "on" => "1",
                "low" | "0" | "off" => "0",
                other => other,
            };
            w.write_record([
                o.t.to_string(),
                o.pin_name().to_string(),
                "digital".into(),
                logic.into(),
                "logic".into(),
            ])?;
        }
    }
    w.flush()?;
    Ok(())
}

/// Fixed-rate wide CSV. Digital channels hold the last known state;
/// analog channels hold the last microvolt sample. Gaps are not filled
/// with invented transitions.
pub fn write_wide_csv(
    path: impl AsRef<Path>,
    events: &[CaptureEvent],
    interval_ns: i64,
) -> Result<(), CaptureError> {
    if interval_ns <= 0 {
        return Err(CaptureError::Format(
            "wide CSV resampling interval must be positive".into(),
        ));
    }
    let pins: BTreeSet<String> = events.iter().map(|e| e.channel().to_string()).collect();
    if pins.is_empty() {
        let mut f = File::create(path)?;
        writeln!(f, "simulation_time_ns")?;
        return Ok(());
    }
    let t0 = events.iter().map(|e| e.observe.t).min().unwrap_or(0);
    let t1 = events.iter().map(|e| e.observe.t).max().unwrap_or(t0);

    let mut state: BTreeMap<String, String> = pins.iter().map(|p| (p.clone(), String::new())).collect();
    let mut ev_i = 0;
    let mut out = BufWriter::new(File::create(path)?);
    write!(out, "simulation_time_ns")?;
    for p in &pins {
        write!(out, ",{p}")?;
    }
    writeln!(out)?;

    let mut t = t0;
    while t <= t1 {
        while ev_i < events.len() && events[ev_i].observe.t <= t {
            let e = &events[ev_i];
            let val = if let Some(uv) = e.observe.uv {
                uv.get().to_string()
            } else {
                match e.observe.value.as_str() {
                    "high" | "1" | "on" => "1".into(),
                    "low" | "0" | "off" => "0".into(),
                    other => other.to_string(),
                }
            };
            state.insert(e.channel().to_string(), val);
            ev_i += 1;
        }
        write!(out, "{t}")?;
        for p in &pins {
            write!(out, ",{}", state.get(p).map(String::as_str).unwrap_or(""))?;
        }
        writeln!(out)?;
        t = t.saturating_add(interval_ns);
        if t < t0 {
            break;
        }
    }
    out.flush()?;
    Ok(())
}
