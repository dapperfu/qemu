// e200 fork only. Not an upstream QEMU file.

//! Integer engineering units. The harness wire uses nanoseconds and
//! microvolts, so the values that cross the socket are integers.

use std::fmt;

/// A voltage in microvolts. One volt is 1_000_000.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord, Hash)]
pub struct Microvolts(pub i64);

/// The name used by the client examples.
pub type Voltage = Microvolts;

impl Microvolts {
    pub const fn from_microvolts(uv: i64) -> Self {
        Self(uv)
    }

    pub const fn get(self) -> i64 {
        self.0
    }

    /// Round a finite volt value to the nearest microvolt.
    pub fn from_volts(volts: f64) -> Result<Self, String> {
        if !volts.is_finite() {
            return Err("voltage is not a finite number".into());
        }
        let uv = (volts * 1_000_000.0).round();
        if uv < i64::MIN as f64 || uv > i64::MAX as f64 {
            return Err("voltage does not fit in microvolts".into());
        }
        Ok(Self(uv as i64))
    }

    /// `1.0V`, `500mV`, `2500000uV`. The unit is required.
    pub fn parse(text: &str) -> Result<Self, String> {
        let s = text.trim().replace(' ', "");
        let (num, unit) = split_number_unit(&s)?;
        let scale: i64 = match unit {
            "V" | "v" => 1_000_000,
            "mV" | "mv" => 1_000,
            "uV" | "uv" | "µV" => 1,
            "" => return Err("voltage needs a unit, for example 1.0V".into()),
            other => return Err(format!("unknown voltage unit {other}")),
        };
        Ok(Self(parse_fixed(num, scale)?))
    }
}

impl fmt::Display for Microvolts {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        let sign = if self.0 < 0 { "-" } else { "" };
        let uv = self.0.unsigned_abs();
        if uv % 1_000_000 == 0 {
            write!(f, "{sign}{}V", uv / 1_000_000)
        } else if uv % 1_000 == 0 {
            write!(f, "{sign}{}mV", uv / 1_000)
        } else {
            write!(f, "{sign}{uv}uV")
        }
    }
}

/// `10ns`, `100us`, `5ms`, `2s`.
pub fn parse_duration_ns(text: &str) -> Result<i64, String> {
    let s = text.trim().replace(' ', "");
    let (num, unit) = split_number_unit(&s)?;
    let scale: i64 = match unit {
        "ns" => 1,
        "us" | "µs" => 1_000,
        "ms" => 1_000_000,
        "s" => 1_000_000_000,
        "" => return Err("duration needs a unit, for example 10ms".into()),
        other => return Err(format!("unknown duration unit {other}")),
    };
    let ns = parse_fixed(num, scale)?;
    if ns < 0 {
        return Err("duration is negative".into());
    }
    Ok(ns)
}

/// `10Hz`, `1kHz`, `1.5kHz` as a period in nanoseconds, rounded to the
/// nearest nanosecond.
pub fn parse_period_ns(text: &str) -> Result<i64, String> {
    let s = text.trim().replace(' ', "");
    let (num, unit) = split_number_unit(&s)?;
    let millihz_scale: i64 = match unit {
        "Hz" | "hz" => 1_000,
        "kHz" | "khz" => 1_000_000,
        "MHz" | "mhz" => 1_000_000_000,
        "" => return Err("frequency needs a unit, for example 1kHz".into()),
        other => return Err(format!("unknown frequency unit {other}")),
    };
    let millihz = parse_fixed(num, millihz_scale)?;
    if millihz <= 0 {
        return Err("frequency is not positive".into());
    }
    let period = (1_000_000_000_000 + millihz / 2) / millihz;
    if period <= 0 {
        return Err("frequency is too high for a nanosecond period".into());
    }
    Ok(period)
}

/// `25%` or `25.5%` of `period_ns`, rounded to the nearest nanosecond.
pub fn high_ns_from_duty(duty: &str, period_ns: i64) -> Result<i64, String> {
    let s = duty.trim().replace(' ', "");
    let (num, unit) = split_number_unit(&s)?;
    if unit != "%" {
        return Err("duty needs a percent, for example 25%".into());
    }
    if period_ns <= 0 {
        return Err("period is not positive".into());
    }
    // Thousandths of a percent: 25% -> 25000, 25.5% -> 25500.
    let milli_pct = parse_fixed(num, 1_000)?;
    if milli_pct < 0 || milli_pct > 100_000 {
        return Err("duty is outside 0% to 100%".into());
    }
    let high = (i128::from(period_ns) * i128::from(milli_pct) + 50_000) / 100_000;
    i64::try_from(high).map_err(|_| "duty does not fit in nanoseconds".into())
}

fn split_number_unit(s: &str) -> Result<(&str, &str), String> {
    if s.is_empty() {
        return Err("empty quantity".into());
    }
    let bytes = s.as_bytes();
    let mut i = 0;
    if bytes[0] == b'+' || bytes[0] == b'-' {
        i = 1;
    }
    let start_unit = s[i..]
        .find(|c: char| !(c.is_ascii_digit() || c == '.'))
        .map(|off| i + off)
        .unwrap_or(s.len());
    if start_unit == i || (start_unit == i + 1 && bytes.get(i) == Some(&b'.')) {
        return Err(format!("not a number: {s}"));
    }
    Ok((&s[..start_unit], &s[start_unit..]))
}

/// `num` is a decimal. The result is `num * scale`, truncating extra
/// fractional digits after the scale's precision.
fn parse_fixed(num: &str, scale: i64) -> Result<i64, String> {
    let neg = num.starts_with('-');
    let num = num.trim_start_matches(['+', '-']);
    if num.is_empty() || num == "." {
        return Err(format!("not a number: {num}"));
    }
    let (whole, frac) = match num.split_once('.') {
        Some((w, f)) => (w, f),
        None => (num, ""),
    };
    if whole.chars().any(|c| !c.is_ascii_digit()) || frac.chars().any(|c| !c.is_ascii_digit()) {
        return Err(format!("not a number: {num}"));
    }
    let whole: i128 = if whole.is_empty() {
        0
    } else {
        whole.parse().map_err(|_| format!("not a number: {num}"))?
    };
    let mut acc: i128 = 0;
    let mut div: i128 = 1;
    for c in frac.chars().take(12) {
        acc = acc * 10 + i128::from(c.to_digit(10).unwrap());
        div *= 10;
    }
    let scaled = whole
        .checked_mul(i128::from(scale))
        .and_then(|w| acc.checked_mul(i128::from(scale)).map(|f| w + f / div))
        .ok_or_else(|| "quantity overflows".to_string())?;
    let signed = if neg { -scaled } else { scaled };
    i64::try_from(signed).map_err(|_| "quantity overflows".to_string())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn voltages() {
        assert_eq!(Microvolts::parse("1.0V").unwrap().get(), 1_000_000);
        assert_eq!(Microvolts::parse("1V").unwrap().get(), 1_000_000);
        assert_eq!(Microvolts::parse("2.5V").unwrap().get(), 2_500_000);
        assert_eq!(Microvolts::parse("500mV").unwrap().get(), 500_000);
        assert_eq!(Microvolts::parse("2500000uV").unwrap().get(), 2_500_000);
        assert_eq!(Microvolts::parse(" 3.3 V ").unwrap().get(), 3_300_000);
        assert!(Microvolts::parse("1.0").is_err());
    }

    #[test]
    fn times_and_duty() {
        assert_eq!(parse_duration_ns("10ms").unwrap(), 10_000_000);
        assert_eq!(parse_duration_ns("100us").unwrap(), 100_000);
        assert_eq!(parse_duration_ns("5s").unwrap(), 5_000_000_000);
        assert_eq!(parse_period_ns("1000Hz").unwrap(), 1_000_000);
        assert_eq!(parse_period_ns("1kHz").unwrap(), 1_000_000);
        assert_eq!(parse_period_ns("10Hz").unwrap(), 100_000_000);
        assert_eq!(high_ns_from_duty("25%", 1_000_000).unwrap(), 250_000);
        assert_eq!(high_ns_from_duty("0%", 1_000).unwrap(), 0);
        assert_eq!(high_ns_from_duty("100%", 1_000).unwrap(), 1_000);
    }
}
