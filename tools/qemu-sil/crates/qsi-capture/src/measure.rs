// e200 fork only. Not an upstream QEMU file.

use crate::CaptureEvent;

#[derive(Clone, Debug, Default)]
pub struct Measurement {
    pub rising: u64,
    pub falling: u64,
    pub periods_ns: Vec<i64>,
    pub high_ns: Vec<i64>,
    pub low_ns: Vec<i64>,
}

impl Measurement {
    pub fn mean_period_ns(&self) -> Option<f64> {
        mean(&self.periods_ns)
    }

    pub fn mean_duty(&self) -> Option<f64> {
        if self.periods_ns.is_empty() || self.high_ns.is_empty() {
            return None;
        }
        let n = self.periods_ns.len().min(self.high_ns.len());
        let duties: Vec<f64> = self.periods_ns[..n]
            .iter()
            .zip(self.high_ns[..n].iter())
            .filter(|(p, _)| **p > 0)
            .map(|(p, h)| *h as f64 / *p as f64)
            .collect();
        if duties.is_empty() {
            None
        } else {
            Some(duties.iter().sum::<f64>() / duties.len() as f64)
        }
    }

    pub fn frequency_hz(&self) -> Option<f64> {
        self.mean_period_ns().filter(|p| *p > 0.0).map(|p| 1e9 / p)
    }

    pub fn period_jitter_ns(&self) -> Option<f64> {
        let mean = self.mean_period_ns()?;
        if self.periods_ns.len() < 2 {
            return Some(0.0);
        }
        let var = self
            .periods_ns
            .iter()
            .map(|p| {
                let d = *p as f64 - mean;
                d * d
            })
            .sum::<f64>()
            / (self.periods_ns.len() as f64);
        Some(var.sqrt())
    }
}

fn mean(vals: &[i64]) -> Option<f64> {
    if vals.is_empty() {
        None
    } else {
        Some(vals.iter().map(|v| *v as f64).sum::<f64>() / vals.len() as f64)
    }
}

fn is_high(value: &str) -> Option<bool> {
    match value {
        "high" | "1" | "on" => Some(true),
        "low" | "0" | "off" => Some(false),
        _ => None,
    }
}

/// Timing from simulation timestamps of one channel.
pub fn measure_channel(events: &[CaptureEvent], pin: &str) -> Measurement {
    let mut m = Measurement::default();
    let mut last_level: Option<bool> = None;
    let mut last_t: Option<i64> = None;
    let mut last_rise: Option<i64> = None;
    let mut high_start: Option<i64> = None;
    let mut low_start: Option<i64> = None;

    for ev in events.iter().filter(|e| e.channel() == pin) {
        let Some(level) = is_high(&ev.observe.value) else {
            continue;
        };
        let t = ev.observe.t;
        if let (Some(prev), Some(pt)) = (last_level, last_t) {
            if level && !prev {
                m.rising += 1;
                if let Some(lr) = last_rise {
                    m.periods_ns.push(t - lr);
                }
                last_rise = Some(t);
                high_start = Some(t);
                if let Some(ls) = low_start {
                    m.low_ns.push(t - ls);
                }
            } else if !level && prev {
                m.falling += 1;
                low_start = Some(t);
                if let Some(hs) = high_start {
                    m.high_ns.push(t - hs);
                }
            } else if level == prev {
                // Same level: ignore duplicate samples.
                let _ = pt;
            }
        }
        last_level = Some(level);
        last_t = Some(t);
    }
    m
}

#[cfg(test)]
mod tests {
    use super::*;
    use qsi_protocol::Observe;

    fn obs(t: i64, pin: &str, value: &str) -> CaptureEvent {
        CaptureEvent::from_observe(Observe {
            seq: 0,
            t,
            id: format!("net:{pin}"),
            value: value.into(),
            net: Some(pin.into()),
            pad: Some(pin.into()),
            uv: None,
            direction: None,
            function: None,
            cause: None,
            contention: false,
            fault: None,
            adc: vec![],
        })
    }

    #[test]
    fn pwm_25_percent() {
        // 1 kHz, 25% duty: high 250 us, low 750 us.
        let mut events = Vec::new();
        for i in 0..4 {
            let base = i * 1_000_000;
            events.push(obs(base, "PA0", "high"));
            events.push(obs(base + 250_000, "PA0", "low"));
        }
        let m = measure_channel(&events, "PA0");
        // The opening high is a level, not a rising edge from low.
        assert_eq!(m.rising, 3);
        assert_eq!(m.falling, 4);
        assert!((m.mean_duty().unwrap() - 0.25).abs() < 1e-9);
        assert!((m.frequency_hz().unwrap() - 1000.0).abs() < 1e-6);
    }
}
