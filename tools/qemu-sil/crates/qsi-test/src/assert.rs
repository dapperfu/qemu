// e200 fork only. Not an upstream QEMU file.

use crate::scenario::{AssertionCfg, Scenario};
use qsi_capture::{measure_channel, CaptureEvent};
use qsi_protocol::parse_duration_ns;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Outcome {
    Pass,
    Fail,
    Inconclusive,
}

#[derive(Clone, Debug)]
pub struct AssertionResult {
    pub kind: String,
    pub pin: String,
    pub outcome: Outcome,
    pub detail: String,
}

pub fn evaluate(sc: &Scenario, events: &[CaptureEvent], t0: i64) -> Vec<AssertionResult> {
    sc.assertions
        .iter()
        .map(|a| evaluate_one(sc, a, events, t0))
        .collect()
}

fn alias<'a>(sc: &'a Scenario, name: &'a str) -> &'a str {
    sc.aliases.get(name).map(String::as_str).unwrap_or(name)
}

fn window_events<'a>(
    events: &'a [CaptureEvent],
    pin: &str,
    start: i64,
    end: i64,
) -> Vec<&'a CaptureEvent> {
    events
        .iter()
        .filter(|e| {
            e.channel() == pin
                || e.observe.id == pin
                || e.observe.pad.as_deref() == Some(pin)
                || e.observe.net.as_deref() == Some(pin)
        })
        .filter(|e| e.observe.t >= start && e.observe.t <= end)
        .collect()
}

fn evaluate_one(sc: &Scenario, a: &AssertionCfg, events: &[CaptureEvent], t0: i64) -> AssertionResult {
    let pin = alias(sc, &a.pin).to_string();
    let (start, end) = match &a.window {
        Some(w) => (
            t0 + parse_duration_ns(&w.start).unwrap_or(0),
            t0 + parse_duration_ns(&w.end).unwrap_or(0),
        ),
        None => {
            let t_min = events.iter().map(|e| e.observe.t).min().unwrap_or(t0);
            let t_max = events.iter().map(|e| e.observe.t).max().unwrap_or(t0);
            (t_min, t_max)
        }
    };
    let slice: Vec<CaptureEvent> = window_events(events, &pin, start, end)
        .into_iter()
        .cloned()
        .collect();

    match a.kind.as_str() {
        "digital_state" => {
            let expected = a.expected.as_deref().unwrap_or("low");
            if slice.is_empty() {
                return res(a, &pin, Outcome::Inconclusive, "no samples in window");
            }
            let bad: Vec<_> = slice
                .iter()
                .filter(|e| !value_matches(&e.observe.value, expected))
                .collect();
            if bad.is_empty() {
                res(a, &pin, Outcome::Pass, format!("held {expected}"))
            } else {
                res(
                    a,
                    &pin,
                    Outcome::Fail,
                    format!("{} samples were not {expected}", bad.len()),
                )
            }
        }
        "rising_edge" | "falling_edge" => {
            let want_rise = a.kind.starts_with('r');
            let m = measure_channel(&slice, &pin);
            let count = if want_rise { m.rising } else { m.falling };
            if slice.is_empty() {
                res(a, &pin, Outcome::Inconclusive, "no capture in window")
            } else if count > 0 {
                res(a, &pin, Outcome::Pass, format!("{count} edges"))
            } else {
                res(a, &pin, Outcome::Fail, "no matching edge")
            }
        }
        "edge_count" => {
            let m = measure_channel(&slice, &pin);
            let total = m.rising + m.falling;
            let min = parse_pct_or_num(a.minimum.as_deref()).unwrap_or(0.0) as u64;
            let max = parse_pct_or_num(a.maximum.as_deref()).unwrap_or(u64::MAX as f64) as u64;
            if slice.is_empty() {
                res(a, &pin, Outcome::Inconclusive, "no capture in window")
            } else if total >= min && total <= max {
                res(a, &pin, Outcome::Pass, format!("{total} edges"))
            } else {
                res(
                    a,
                    &pin,
                    Outcome::Fail,
                    format!("{total} edges, expected {min}..{max}"),
                )
            }
        }
        "pwm_duty" | "duty_cycle" => {
            let m = measure_channel(&slice, &pin);
            let Some(duty) = m.mean_duty() else {
                return res(a, &pin, Outcome::Inconclusive, "not enough edges for duty");
            };
            let min = parse_percent(a.minimum.as_deref().unwrap_or("0%"));
            let max = parse_percent(a.maximum.as_deref().unwrap_or("100%"));
            match (min, max) {
                (Ok(lo), Ok(hi)) if duty >= lo && duty <= hi => res(
                    a,
                    &pin,
                    Outcome::Pass,
                    format!("duty {:.2}%", duty * 100.0),
                ),
                (Ok(lo), Ok(hi)) => res(
                    a,
                    &pin,
                    Outcome::Fail,
                    format!("duty {:.2}%, expected {:.2}%..{:.2}%", duty * 100.0, lo * 100.0, hi * 100.0),
                ),
                (Err(e), _) | (_, Err(e)) => res(a, &pin, Outcome::Fail, e),
            }
        }
        "frequency" | "frequency_range" => {
            let m = measure_channel(&slice, &pin);
            let Some(hz) = m.frequency_hz() else {
                return res(a, &pin, Outcome::Inconclusive, "not enough periods");
            };
            let min = parse_pct_or_num(a.minimum.as_deref()).unwrap_or(0.0);
            let max = parse_pct_or_num(a.maximum.as_deref()).unwrap_or(f64::MAX);
            if hz >= min && hz <= max {
                res(a, &pin, Outcome::Pass, format!("{hz:.3} Hz"))
            } else {
                res(
                    a,
                    &pin,
                    Outcome::Fail,
                    format!("{hz:.3} Hz, expected {min}..{max}"),
                )
            }
        }
        "analog_range" => {
            let vals: Vec<i64> = slice.iter().filter_map(|e| e.observe.uv.map(|v| v.get())).collect();
            if vals.is_empty() {
                return res(a, &pin, Outcome::Inconclusive, "no analog samples");
            }
            let lo = match a.minimum.as_deref() {
                Some(s) => match microvolts_parse(s) {
                    Ok(v) => v,
                    Err(e) => return res(a, &pin, Outcome::Fail, e),
                },
                None => i64::MIN,
            };
            let hi = match a.maximum.as_deref() {
                Some(s) => match microvolts_parse(s) {
                    Ok(v) => v,
                    Err(e) => return res(a, &pin, Outcome::Fail, e),
                },
                None => i64::MAX,
            };
            let bad = vals.iter().filter(|v| **v < lo || **v > hi).count();
            if bad == 0 {
                res(
                    a,
                    &pin,
                    Outcome::Pass,
                    format!("{} samples in range", vals.len()),
                )
            } else {
                res(a, &pin, Outcome::Fail, format!("{bad} samples out of range"))
            }
        }
        other => res(
            a,
            &pin,
            Outcome::Fail,
            format!("unsupported assertion type {other}"),
        ),
    }
}

fn microvolts_parse(s: &str) -> Result<i64, String> {
    qsi_protocol::Microvolts::parse(s).map(|v| v.get())
}

fn value_matches(got: &str, expected: &str) -> bool {
    let e = expected.to_ascii_lowercase();
    match e.as_str() {
        "low" | "0" => matches!(got, "low" | "0" | "off"),
        "high" | "1" => matches!(got, "high" | "1" | "on"),
        other => got.eq_ignore_ascii_case(other),
    }
}

fn parse_percent(s: &str) -> Result<f64, String> {
    let t = s.trim().trim_end_matches('%');
    t.parse::<f64>()
        .map(|v| v / 100.0)
        .map_err(|_| format!("not a percent: {s}"))
}

fn parse_pct_or_num(s: Option<&str>) -> Option<f64> {
    let s = s?;
    if s.ends_with('%') {
        parse_percent(s).ok().map(|v| v * 100.0)
    } else if let Ok(v) = s.parse::<f64>() {
        Some(v)
    } else {
        None
    }
}

fn res(
    a: &AssertionCfg,
    pin: &str,
    outcome: Outcome,
    detail: impl Into<String>,
) -> AssertionResult {
    AssertionResult {
        kind: a.kind.clone(),
        pin: pin.to_string(),
        outcome,
        detail: detail.into(),
    }
}
