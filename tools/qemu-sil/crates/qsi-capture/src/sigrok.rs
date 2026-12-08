// e200 fork only. Not an upstream QEMU file.

//! Sigrok session (`.sr`) export. Logic captures are sample-based, so
//! irregular events are converted onto a requested grid. A warning is
//! returned when the grid can hide edges. Keep the event capture too.

use crate::{CaptureError, CaptureEvent};
use std::collections::{BTreeMap, BTreeSet};
use std::fs::File;
use std::io::{Cursor, Write};
use std::path::Path;
use zip::write::SimpleFileOptions;
use zip::ZipWriter;

#[derive(Clone, Debug)]
pub struct SigrokOptions {
    pub sample_rate_hz: u64,
}

#[derive(Clone, Debug)]
pub struct SigrokReport {
    pub samples: u64,
    pub channels: usize,
    pub hidden_edges: u64,
}

pub fn write_sigrok(
    path: impl AsRef<Path>,
    events: &[CaptureEvent],
    opts: &SigrokOptions,
) -> Result<SigrokReport, CaptureError> {
    if opts.sample_rate_hz == 0 {
        return Err(CaptureError::Format("sample rate must be positive".into()));
    }
    let pins: Vec<String> = events
        .iter()
        .filter(|e| e.observe.uv.is_none())
        .map(|e| e.channel().to_string())
        .collect::<BTreeSet<_>>()
        .into_iter()
        .collect();
    if pins.is_empty() {
        return Err(CaptureError::Format("no digital channels to export".into()));
    }

    let t0 = events.iter().map(|e| e.observe.t).min().unwrap_or(0).max(0) as u64;
    let t1 = events.iter().map(|e| e.observe.t).max().unwrap_or(0).max(0) as u64;
    let period_ns = 1_000_000_000u64 / opts.sample_rate_hz;
    if period_ns == 0 {
        return Err(CaptureError::Format("sample rate is too high".into()));
    }
    let n_samples = ((t1 - t0) / period_ns) + 1;

    let mut levels: BTreeMap<String, u8> = pins.iter().map(|p| (p.clone(), 0)).collect();
    let mut hidden = 0u64;
    let sample_at = |t: u64| -> usize {
        ((t.saturating_sub(t0)) / period_ns).min(n_samples.saturating_sub(1)) as usize
    };

    // Detect edges that fall into the same sample bin as a prior edge.
    let mut last_bin: BTreeMap<String, Option<usize>> = pins.iter().map(|p| (p.clone(), None)).collect();
    for ev in events.iter().filter(|e| e.observe.uv.is_none()) {
        let pin = ev.channel().to_string();
        let bin = sample_at(ev.observe.t.max(0) as u64);
        if let Some(Some(prev)) = last_bin.get(&pin) {
            if *prev == bin {
                hidden += 1;
            }
        }
        last_bin.insert(pin, Some(bin));
    }

    let mut probes: Vec<Vec<u8>> = pins.iter().map(|_| vec![0u8; n_samples as usize]).collect();
    let mut ev_i = 0;
    let sorted: Vec<&CaptureEvent> = events.iter().filter(|e| e.observe.uv.is_none()).collect();
    for s in 0..n_samples as usize {
        let t = t0 + s as u64 * period_ns;
        while ev_i < sorted.len() && sorted[ev_i].observe.t as u64 <= t {
            let e = sorted[ev_i];
            let level = match e.observe.value.as_str() {
                "high" | "1" | "on" => 1,
                _ => 0,
            };
            levels.insert(e.channel().to_string(), level);
            ev_i += 1;
        }
        for (i, pin) in pins.iter().enumerate() {
            probes[i][s] = *levels.get(pin).unwrap_or(&0);
        }
    }

    let file = File::create(path)?;
    let mut zip = ZipWriter::new(file);
    let opts_zip = SimpleFileOptions::default().compression_method(zip::CompressionMethod::Deflated);
    zip.start_file("version", opts_zip)?;
    zip.write_all(b"2")?;
    zip.start_file("metadata", opts_zip)?;
    let mut meta = String::from("[global]\nsigrok version=0.5.0\n\n[device 1]\ncapturefile=logic-1\ntotal probes=");
    meta.push_str(&pins.len().to_string());
    meta.push('\n');
    meta.push_str(&format!("samplerate={} Hz\n", opts.sample_rate_hz));
    meta.push_str("total analog=0\n");
    for (i, pin) in pins.iter().enumerate() {
        meta.push_str(&format!("probe{}={pin}\n", i + 1));
    }
    zip.write_all(meta.as_bytes())?;

    // Packed units of 1 sample across probes, little-endian bit packing
    // per sigrok: for <=8 probes, one byte per sample.
    if pins.len() > 8 {
        return Err(CaptureError::Format(
            "sigrok export supports at most 8 digital channels here".into(),
        ));
    }
    let mut logic = Cursor::new(Vec::with_capacity(n_samples as usize));
    for s in 0..n_samples as usize {
        let mut byte = 0u8;
        for (i, _) in pins.iter().enumerate() {
            if probes[i][s] != 0 {
                byte |= 1 << i;
            }
        }
        logic.get_mut().push(byte);
    }
    zip.start_file("logic-1-1", opts_zip)?;
    zip.write_all(logic.get_ref())?;
    zip.finish()?;

    Ok(SigrokReport {
        samples: n_samples,
        channels: pins.len(),
        hidden_edges: hidden,
    })
}
