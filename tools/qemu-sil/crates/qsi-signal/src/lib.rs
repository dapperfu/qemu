//! Waveform expansion for the e200 SIL harness.
//!
//! e200 fork only. Not an upstream QEMU file. Short schedules expand to
//! timed `DRIVE` requests. Long free-running waveforms need the bridge's
//! compact `WAVE` request once QEMU accepts it.

use qsi_protocol::{Drive, Microvolts, Wave, WaveShape};
use thiserror::Error;

#[derive(Debug, Error)]
pub enum SignalError {
    #[error("{0}")]
    Invalid(String),
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct TimedDrive {
    pub t_offset_ns: i64,
    pub drive: Drive,
}

/// Expand a square / PWM into timed drives. `count` is the number of
/// periods. The deferred queue on QEMU holds 4096 requests.
pub fn expand_square(
    period_ns: i64,
    high_ns: i64,
    count: u64,
    release_at_end: bool,
) -> Result<Vec<TimedDrive>, SignalError> {
    if period_ns <= 0 {
        return Err(SignalError::Invalid("period must be positive".into()));
    }
    if high_ns < 0 || high_ns > period_ns {
        return Err(SignalError::Invalid("high time is outside the period".into()));
    }
    let mut out = Vec::new();
    for i in 0..count {
        let base = i as i64 * period_ns;
        if high_ns == 0 {
            out.push(TimedDrive {
                t_offset_ns: base,
                drive: Drive::Strong(0),
            });
        } else if high_ns == period_ns {
            out.push(TimedDrive {
                t_offset_ns: base,
                drive: Drive::Strong(1),
            });
        } else {
            out.push(TimedDrive {
                t_offset_ns: base,
                drive: Drive::Strong(1),
            });
            out.push(TimedDrive {
                t_offset_ns: base + high_ns,
                drive: Drive::Strong(0),
            });
        }
    }
    if release_at_end {
        out.push(TimedDrive {
            t_offset_ns: count as i64 * period_ns,
            drive: Drive::Release,
        });
    }
    Ok(out)
}

pub fn expand_pulse(width_ns: i64, delay_ns: i64) -> Result<Vec<TimedDrive>, SignalError> {
    if width_ns <= 0 {
        return Err(SignalError::Invalid("pulse width must be positive".into()));
    }
    if delay_ns < 0 {
        return Err(SignalError::Invalid("delay is negative".into()));
    }
    Ok(vec![
        TimedDrive {
            t_offset_ns: delay_ns,
            drive: Drive::Strong(1),
        },
        TimedDrive {
            t_offset_ns: delay_ns + width_ns,
            drive: Drive::Strong(0),
        },
    ])
}

fn analog_samples(
    period_ns: i64,
    step_ns: i64,
    count: u64,
    sample: impl Fn(i64) -> i64,
) -> Result<Vec<TimedDrive>, SignalError> {
    if period_ns <= 0 || step_ns <= 0 {
        return Err(SignalError::Invalid("period and step must be positive".into()));
    }
    let steps_per = period_ns / step_ns;
    if steps_per <= 0 {
        return Err(SignalError::Invalid("step is longer than the period".into()));
    }
    let mut out = Vec::new();
    for i in 0..count {
        for s in 0..steps_per {
            let t = i as i64 * period_ns + s * step_ns;
            let phase = s * step_ns;
            out.push(TimedDrive {
                t_offset_ns: t,
                drive: Drive::Analog(Microvolts(sample(phase))),
            });
        }
    }
    Ok(out)
}

pub fn expand_sine(
    period_ns: i64,
    step_ns: i64,
    offset_uv: i64,
    amplitude_uv: i64,
    count: u64,
) -> Result<Vec<TimedDrive>, SignalError> {
    analog_samples(period_ns, step_ns, count, |phase| {
        let angle = std::f64::consts::TAU * (phase as f64) / (period_ns as f64);
        offset_uv + (amplitude_uv as f64 * angle.sin()).round() as i64
    })
}

pub fn expand_triangle(
    period_ns: i64,
    step_ns: i64,
    offset_uv: i64,
    amplitude_uv: i64,
    count: u64,
) -> Result<Vec<TimedDrive>, SignalError> {
    analog_samples(period_ns, step_ns, count, |phase| {
        let half = period_ns / 2;
        let tri = if phase <= half {
            if half == 0 {
                0.0
            } else {
                -1.0 + 2.0 * (phase as f64) / (half as f64)
            }
        } else if half == 0 {
            0.0
        } else {
            1.0 - 2.0 * ((phase - half) as f64) / (half as f64)
        };
        offset_uv + (amplitude_uv as f64 * tri).round() as i64
    })
}

pub fn expand_sawtooth(
    period_ns: i64,
    step_ns: i64,
    offset_uv: i64,
    amplitude_uv: i64,
    count: u64,
) -> Result<Vec<TimedDrive>, SignalError> {
    analog_samples(period_ns, step_ns, count, |phase| {
        let saw = if period_ns == 0 {
            0.0
        } else {
            -1.0 + 2.0 * (phase as f64) / (period_ns as f64)
        };
        offset_uv + (amplitude_uv as f64 * saw).round() as i64
    })
}

pub fn expand_ramp(
    from_uv: i64,
    to_uv: i64,
    duration_ns: i64,
    step_ns: i64,
) -> Result<Vec<TimedDrive>, SignalError> {
    if duration_ns <= 0 || step_ns <= 0 {
        return Err(SignalError::Invalid("duration and step must be positive".into()));
    }
    let steps = duration_ns / step_ns;
    let mut out = Vec::with_capacity((steps + 1) as usize);
    for s in 0..=steps {
        let t = s * step_ns;
        let uv = if steps == 0 {
            to_uv
        } else {
            from_uv + (to_uv - from_uv) * s / steps
        };
        out.push(TimedDrive {
            t_offset_ns: t,
            drive: Drive::Analog(Microvolts(uv)),
        });
    }
    Ok(out)
}

/// Prefer a compact `WAVE` when the expanded schedule would fill the
/// deferred queue. The bridge refuses `WAVE` until it implements it.
pub const DEFERRED_SOFT_LIMIT: usize = 4096;

pub fn prefer_compact(wave: &Wave) -> bool {
    let edges = match &wave.shape {
        WaveShape::Square { count, high_ns, period_ns, .. } => {
            let per = if *high_ns == 0 || *high_ns == *period_ns { 1 } else { 2 };
            (*count as usize).saturating_mul(per).saturating_add(usize::from(wave.release))
        }
        WaveShape::Sine {
            period_ns,
            step_ns,
            count,
            ..
        }
        | WaveShape::Triangle {
            period_ns,
            step_ns,
            count,
            ..
        }
        | WaveShape::Sawtooth {
            period_ns,
            step_ns,
            count,
            ..
        } => {
            let steps = (*period_ns / (*step_ns).max(1)).max(0) as usize;
            steps.saturating_mul(*count as usize)
        }
        WaveShape::Ramp {
            duration_ns,
            step_ns,
            ..
        } => ((*duration_ns / (*step_ns).max(1)) as usize).saturating_add(1),
    };
    edges > DEFERRED_SOFT_LIMIT
}

pub fn expand_wave(wave: &Wave) -> Result<Vec<TimedDrive>, SignalError> {
    let mut out = match &wave.shape {
        WaveShape::Square {
            period_ns,
            high_ns,
            count,
        } => expand_square(*period_ns, *high_ns, *count, false)?,
        WaveShape::Sine {
            period_ns,
            step_ns,
            offset_uv,
            amplitude_uv,
            count,
        } => expand_sine(*period_ns, *step_ns, *offset_uv, *amplitude_uv, *count)?,
        WaveShape::Triangle {
            period_ns,
            step_ns,
            offset_uv,
            amplitude_uv,
            count,
        } => expand_triangle(*period_ns, *step_ns, *offset_uv, *amplitude_uv, *count)?,
        WaveShape::Sawtooth {
            period_ns,
            step_ns,
            offset_uv,
            amplitude_uv,
            count,
        } => expand_sawtooth(*period_ns, *step_ns, *offset_uv, *amplitude_uv, *count)?,
        WaveShape::Ramp {
            from_uv,
            to_uv,
            duration_ns,
            step_ns,
        } => expand_ramp(*from_uv, *to_uv, *duration_ns, *step_ns)?,
    };
    if wave.release {
        let t = out.last().map(|d| d.t_offset_ns).unwrap_or(0);
        out.push(TimedDrive {
            t_offset_ns: t,
            drive: Drive::Release,
        });
    }
    Ok(out)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn pwm_edges() {
        let edges = expand_square(1_000_000, 250_000, 2, true).unwrap();
        assert_eq!(edges.len(), 5);
        assert_eq!(edges[0].drive, Drive::Strong(1));
        assert_eq!(edges[1].t_offset_ns, 250_000);
        assert_eq!(edges[4].drive, Drive::Release);
    }
}
