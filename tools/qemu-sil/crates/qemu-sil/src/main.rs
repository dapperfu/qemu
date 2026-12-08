//! qemu-sil: laboratory CLI for the e200 SIL harness.
//!
//! e200 fork only (github.com/dapperfu/qemu, branch e200-vle-mpc5744p).
//! Not an upstream QEMU file. Speaks protocol version 2 on the harness
//! chardev; QMP is only for machine lifecycle.

mod cli;

use anyhow::{bail, Context, Result};
use clap::Parser;
use cli::{Cli, Command};
use qsi_capture::{
    measure_channel, write_event_csv, write_sigrok, write_vcd, write_wide_csv, CaptureEvent,
    JsonlWriter, NativeHeader, NativeWriter, SigrokOptions, VcdOptions,
};
use qsi_client::{Client, DigitalState, Event, FaultKind, Hello, Microvolts, Qmp, Wave, WaveShape};
use qsi_protocol::{
    high_ns_from_duty, parse_duration_ns, parse_period_ns, Drive,
};
use qsi_signal::{expand_pulse, expand_wave, prefer_compact};
use qsi_test::{load_scenario, run_scenario, write_junit, Outcome};
use std::path::{Path, PathBuf};
use std::time::{SystemTime, UNIX_EPOCH};
use tracing_subscriber::EnvFilter;

#[tokio::main]
async fn main() {
    let code = match run().await {
        Ok(code) => code,
        Err(err) => {
            eprintln!("error: {err:#}");
            1
        }
    };
    std::process::exit(code);
}

async fn run() -> Result<i32> {
    let cli = Cli::parse();
    tracing_subscriber::fmt()
        .with_env_filter(EnvFilter::from_default_env())
        .with_writer(std::io::stderr)
        .init();

    match cli.cmd {
        Command::Pin(cmd) => pin_cmd(&cli.socket, cmd).await?,
        Command::Analog(cmd) => analog_cmd(&cli.socket, cmd).await?,
        Command::Fault(cmd) => fault_cmd(&cli.socket, cmd).await?,
        Command::Capture(cmd) => capture_cmd(&cli.socket, cmd).await?,
        Command::Generate(cmd) => generate_cmd(&cli.socket, cmd).await?,
        Command::Convert(cmd) => convert_cmd(cmd)?,
        Command::Test(cmd) => return test_cmd(&cli.socket, cmd).await,
        Command::Qmp(cmd) => qmp_cmd(cli.qmp.as_deref(), cmd).await?,
        Command::Info => {
            let c = connect_hello(&cli.socket, Hello::default()).await?;
            print_info(c.ready().unwrap());
        }
    }
    Ok(0)
}

async fn connect_hello(socket: &Path, hello: Hello) -> Result<Client> {
    let mut client = Client::connect(socket)
        .await
        .with_context(|| format!("connect {}", socket.display()))?;
    client.hello(hello).await?;
    Ok(client)
}

fn print_info(ready: &qsi_client::Ready) {
    println!(
        "{} Rev. {} ({}), {}, codec {}, map hash {}",
        ready.board, ready.rev, ready.source, ready.soc, ready.codec, ready.map_hash
    );
    println!(
        "session {}  mode {}  io {} mV  max_deferred {}",
        ready.session, ready.mode, ready.io_mv, ready.max_deferred
    );
    if let Some(d) = &ready.on_disconnect {
        println!("on_disconnect {d}");
    }
    for f in &ready.features {
        println!("feature {f}");
    }
}

async fn pin_cmd(socket: &Path, cmd: cli::PinCmd) -> Result<()> {
    let mut client = connect_hello(socket, Hello::default()).await?;
    match cmd {
        cli::PinCmd::List => {
            for line in client.inventory().unwrap().list_lines() {
                println!("{line}");
            }
        }
        cli::PinCmd::Get { pin } => {
            let obs = client.sample(&pin).await?;
            println!("{}", serde_json::to_string_pretty(&obs_json(&obs))?);
        }
        cli::PinCmd::Set { pin, state } => {
            let state = DigitalState::parse(&state).map_err(anyhow::Error::msg)?;
            let ack = client.set_digital(&pin, state, None).await?;
            if ack.bool("contention").unwrap_or(false) {
                eprintln!("warning: contention on {pin}");
            }
        }
        cli::PinCmd::Release { pin } => {
            client.release(&pin, None).await?;
        }
        cli::PinCmd::SetMany { assignments } => {
            let mut pairs = Vec::new();
            for a in assignments {
                let (name, val) = a
                    .split_once('=')
                    .ok_or_else(|| anyhow::anyhow!("expected PIN=state, got {a}"))?;
                pairs.push((
                    name.to_string(),
                    DigitalState::parse(val).map_err(anyhow::Error::msg)?,
                ));
            }
            client.set_many(&pairs, None).await?;
        }
        cli::PinCmd::Watch { pins, seconds } => {
            let filter: Vec<String> = pins;
            let end = tokio::time::Instant::now() + std::time::Duration::from_secs_f64(seconds);
            while tokio::time::Instant::now() < end {
                match tokio::time::timeout(
                    std::time::Duration::from_millis(200),
                    client.next_event(),
                )
                .await
                {
                    Ok(Ok(Event::Observe(o))) => {
                        if filter.is_empty()
                            || filter.iter().any(|p| {
                                o.pin_name() == p
                                    || o.id == *p
                                    || o.pad.as_deref() == Some(p)
                                    || o.net.as_deref() == Some(p)
                            })
                        {
                            println!(
                                "t={} seq={} {} {}",
                                o.t,
                                o.seq,
                                o.pin_name(),
                                o.value
                            );
                        }
                    }
                    Ok(Ok(_)) => {}
                    Ok(Err(e)) => return Err(e.into()),
                    Err(_) => {}
                }
            }
        }
    }
    Ok(())
}

async fn analog_cmd(socket: &Path, cmd: cli::AnalogCmd) -> Result<()> {
    let mut client = connect_hello(socket, Hello::default()).await?;
    match cmd {
        cli::AnalogCmd::Set { pin, voltage } => {
            let uv = Microvolts::parse(&voltage).map_err(anyhow::Error::msg)?;
            client.set_voltage(&pin, uv, None).await?;
        }
        cli::AnalogCmd::Get { pin } => {
            let obs = client.sample(&pin).await?;
            println!("{}", serde_json::to_string_pretty(&obs_json(&obs))?);
        }
    }
    Ok(())
}

async fn fault_cmd(socket: &Path, cmd: cli::FaultCmd) -> Result<()> {
    let mut client = connect_hello(socket, Hello::default()).await?;
    match cmd {
        cli::FaultCmd::Inject {
            pin,
            type_,
            at,
            duration,
            mv,
        } => {
            let kind = FaultKind::parse(&type_).map_err(anyhow::Error::msg)?;
            let t = if let Some(at) = at {
                let ready_t = client.ready().map(|r| r.quantum_ns).unwrap_or(0);
                let _ = ready_t;
                // Relative to "now": sample once to learn virtual time if needed.
                Some(parse_duration_ns(&at).map_err(anyhow::Error::msg)?)
            } else {
                None
            };
            // `at` without a known epoch is treated as absolute virtual time when
            // it looks large; relative delays need lockstep. Apply immediately
            // when `at` is omitted.
            let abs_t = t;
            client.fault(&pin, kind, mv, abs_t).await?;
            if let Some(dur) = duration {
                let ns = parse_duration_ns(&dur).map_err(anyhow::Error::msg)?;
                tokio::time::sleep(std::time::Duration::from_nanos(ns as u64)).await;
                client
                    .fault(&pin, FaultKind::None, None, None)
                    .await?;
            }
        }
    }
    Ok(())
}

async fn capture_cmd(socket: &Path, cmd: cli::CaptureCmd) -> Result<()> {
    let hello = if cmd.lockstep {
        Hello::lockstep(
            cmd.quantum
                .as_deref()
                .map(parse_duration_ns)
                .transpose()
                .map_err(anyhow::Error::msg)?
                .unwrap_or(1_000_000),
        )
    } else {
        Hello::default()
    };
    let mut client = connect_hello(socket, hello).await?;
    let duration = parse_duration_ns(&cmd.duration).map_err(anyhow::Error::msg)?;
    let pins = if cmd.all_pins {
        Vec::new()
    } else {
        cmd.pins
            .split(',')
            .map(|s| s.trim().to_string())
            .filter(|s| !s.is_empty())
            .collect::<Vec<_>>()
    };

    let mut events = Vec::new();
    if cmd.lockstep {
        let t0 = match client.last_sync() {
            Some(Event::Sync { t, .. }) => *t,
            _ => 0,
        };
        let until = t0 + duration;
        while match client.last_sync() {
            Some(Event::Sync { t, .. }) => *t < until,
            _ => false,
        } {
            let now = match client.last_sync() {
                Some(Event::Sync { t, .. }) => *t,
                _ => break,
            };
            client.step(Some((now + client.ready().unwrap().quantum_ns).min(until))).await?;
            for ev in client.drain_pending() {
                if let Event::Observe(o) = ev {
                    if pins.is_empty() || pin_match(&o, &pins) {
                        events.push(CaptureEvent::from_observe(o));
                    }
                }
            }
        }
    } else {
        let end = tokio::time::Instant::now() + std::time::Duration::from_nanos(duration as u64);
        while tokio::time::Instant::now() < end {
            match tokio::time::timeout(std::time::Duration::from_millis(50), client.next_event())
                .await
            {
                Ok(Ok(Event::Observe(o))) => {
                    if pins.is_empty() || pin_match(&o, &pins) {
                        let mut ev = CaptureEvent::from_observe(o);
                        ev.wall_ns = Some(
                            SystemTime::now()
                                .duration_since(UNIX_EPOCH)
                                .unwrap_or_default()
                                .as_nanos() as i64,
                        );
                        events.push(ev);
                    }
                }
                Ok(Ok(_)) => {}
                Ok(Err(e)) => return Err(e.into()),
                Err(_) => {}
            }
        }
    }

    write_capture(&cmd.output, &events, cmd.sample_rate.as_deref(), cmd.interval.as_deref())?;
    for pin in &pins {
        let m = measure_channel(&events, pin);
        if let Some(hz) = m.frequency_hz() {
            println!(
                "{pin}: rising={} falling={} freq={:.3}Hz duty={:.1}%",
                m.rising,
                m.falling,
                hz,
                m.mean_duty().unwrap_or(0.0) * 100.0
            );
        }
    }
    println!("wrote {} events to {}", events.len(), cmd.output.display());
    Ok(())
}

fn pin_match(o: &qsi_protocol::Observe, pins: &[String]) -> bool {
    pins.iter().any(|p| {
        o.pin_name() == p || o.id == *p || o.pad.as_deref() == Some(p) || o.net.as_deref() == Some(p)
    })
}

fn write_capture(
    path: &Path,
    events: &[CaptureEvent],
    sample_rate: Option<&str>,
    interval: Option<&str>,
) -> Result<()> {
    let ext = path.extension().and_then(|e| e.to_str()).unwrap_or("");
    match ext {
        "vcd" => write_vcd(path, events, &VcdOptions::default())?,
        "csv" => {
            if let Some(iv) = interval {
                let ns = parse_duration_ns(iv).map_err(anyhow::Error::msg)?;
                write_wide_csv(path, events, ns)?;
            } else {
                write_event_csv(path, events)?;
            }
        }
        "jsonl" => {
            let mut w = JsonlWriter::create(path)?;
            for ev in events {
                w.write_event(ev)?;
            }
            w.flush()?;
        }
        "qsi" => {
            let mut w = NativeWriter::create(path, &NativeHeader::default())?;
            for ev in events {
                w.write_event(ev)?;
            }
            w.flush()?;
        }
        "sr" => {
            let hz = sample_rate
                .map(|s| {
                    // Accept 10MHz or bare integer Hz.
                    if let Ok(p) = parse_period_ns(s) {
                        Ok((1_000_000_000 / p) as u64)
                    } else {
                        s.trim()
                            .trim_end_matches("Hz")
                            .trim_end_matches("hz")
                            .parse::<u64>()
                            .map_err(|e| anyhow::anyhow!("{e}"))
                    }
                })
                .transpose()?
                .unwrap_or(1_000_000);
            let report = write_sigrok(path, events, &SigrokOptions { sample_rate_hz: hz })?;
            if report.hidden_edges > 0 {
                eprintln!(
                    "warning: {} transitions share a sample bin at {hz} Hz; keep the event capture",
                    report.hidden_edges
                );
            }
        }
        _ => bail!("unsupported capture format for {}", path.display()),
    }
    Ok(())
}

async fn generate_cmd(socket: &Path, cmd: cli::GenerateCmd) -> Result<()> {
    let mut client = connect_hello(socket, Hello::default()).await?;
    match cmd {
        cli::GenerateCmd::Pwm {
            pin,
            frequency,
            duty,
            duration,
        } => {
            let period = parse_period_ns(&frequency).map_err(anyhow::Error::msg)?;
            let high = high_ns_from_duty(&duty, period).map_err(anyhow::Error::msg)?;
            let dur = parse_duration_ns(&duration).map_err(anyhow::Error::msg)?;
            let count = (dur / period).max(1) as u64;
            let wave = Wave {
                shape: WaveShape::Square {
                    period_ns: period,
                    high_ns: high,
                    count,
                },
                release: true,
            };
            schedule_wave(&mut client, &pin, &wave).await?;
        }
        cli::GenerateCmd::Pulse { pin, width, delay } => {
            let width = parse_duration_ns(&width).map_err(anyhow::Error::msg)?;
            let delay = delay
                .as_deref()
                .map(parse_duration_ns)
                .transpose()
                .map_err(anyhow::Error::msg)?
                .unwrap_or(0);
            let edges = expand_pulse(width, delay).map_err(anyhow::Error::msg)?;
            // Absolute times need a base; without lockstep, apply relative to "now"
            // by omitting t on the first edge and using host sleep for the rest
            // is wrong. Send timed drives with t omitted for immediate, and
            // for delayed edges use deferred times only in lockstep. Here we
            // drive immediately then sleep for width — only for free mode pulse.
            client
                .drive(
                    &client.resolve(&pin)?.id,
                    Drive::Strong(1),
                    None,
                )
                .await?;
            tokio::time::sleep(std::time::Duration::from_nanos(width as u64)).await;
            client
                .drive(&client.resolve(&pin)?.id, Drive::Strong(0), None)
                .await?;
            let _ = edges;
            let _ = delay;
        }
        cli::GenerateCmd::Sine {
            pin,
            offset,
            amplitude,
            frequency,
            update_interval,
            duration,
        } => {
            let period = parse_period_ns(&frequency).map_err(anyhow::Error::msg)?;
            let step = parse_duration_ns(&update_interval).map_err(anyhow::Error::msg)?;
            let dur = parse_duration_ns(&duration).map_err(anyhow::Error::msg)?;
            let count = (dur / period).max(1) as u64;
            let wave = Wave {
                shape: WaveShape::Sine {
                    period_ns: period,
                    step_ns: step,
                    offset_uv: Microvolts::parse(&offset).map_err(anyhow::Error::msg)?.get(),
                    amplitude_uv: Microvolts::parse(&amplitude)
                        .map_err(anyhow::Error::msg)?
                        .get(),
                    count,
                },
                release: false,
            };
            schedule_wave(&mut client, &pin, &wave).await?;
        }
        cli::GenerateCmd::Ramp {
            pin,
            from,
            to,
            duration,
            update_interval,
        } => {
            let wave = Wave {
                shape: WaveShape::Ramp {
                    from_uv: Microvolts::parse(&from).map_err(anyhow::Error::msg)?.get(),
                    to_uv: Microvolts::parse(&to).map_err(anyhow::Error::msg)?.get(),
                    duration_ns: parse_duration_ns(&duration).map_err(anyhow::Error::msg)?,
                    step_ns: parse_duration_ns(&update_interval).map_err(anyhow::Error::msg)?,
                },
                release: false,
            };
            schedule_wave(&mut client, &pin, &wave).await?;
        }
    }
    Ok(())
}

async fn schedule_wave(client: &mut Client, pin: &str, wave: &Wave) -> Result<()> {
    if prefer_compact(wave) {
        match client.wave(pin, wave, None).await {
            Ok(_) => return Ok(()),
            Err(qsi_client::Error::Refused { code, .. }) if code == "unsupported" => {
                bail!(
                    "waveform needs {} deferred drives; QEMU has no WAVE yet and the queue holds 4096",
                    qsi_signal::DEFERRED_SOFT_LIMIT
                );
            }
            Err(e) => return Err(e.into()),
        }
    }
    let edges = expand_wave(wave).map_err(anyhow::Error::msg)?;
    let id = client.resolve(pin)?.id;
    // Without a known virtual-time base, apply the first edge now and the
    // rest as soon as possible with increasing host delays only when the
    // bridge is in free mode and t is omitted — that is not simulation
    // time. Require timed drives relative to a SAMPLE of current time.
    let now = client.sample(&id).await?.t;
    for edge in edges {
        client
            .drive(&id, edge.drive, Some(now + edge.t_offset_ns))
            .await?;
    }
    Ok(())
}

fn convert_cmd(cmd: cli::ConvertCmd) -> Result<()> {
    let text = std::fs::read_to_string(&cmd.input)?;
    let mut events = Vec::new();
    for (i, line) in text.lines().enumerate() {
        if i == 0 && line.contains("\"qsi\"") {
            continue;
        }
        let v: serde_json::Value = serde_json::from_str(line)?;
        if let Some(obs) = qsi_protocol::Observe::from_value(
            &v,
            v.get("seq").and_then(|x| x.as_i64()).unwrap_or(0),
            v.get("t")
                .or_else(|| v.get("simulation_time_ns"))
                .and_then(|x| x.as_i64())
                .unwrap_or(0),
        ) {
            events.push(CaptureEvent::from_observe(obs));
        }
    }
    write_capture(
        &cmd.output,
        &events,
        cmd.sample_rate.as_deref(),
        None,
    )?;
    Ok(())
}

async fn test_cmd(socket: &Path, cmd: cli::TestCmd) -> Result<i32> {
    match cmd {
        cli::TestCmd::Run {
            path,
            junit,
            out_dir,
        } => {
            let paths = collect_scenarios(&path)?;
            let mut reports = Vec::new();
            let mut status = 0;
            for p in paths {
                let sc = load_scenario(&p)?;
                let mut client = Client::connect(socket).await?;
                let report = run_scenario(&mut client, &sc, out_dir.as_deref()).await?;
                match report.outcome {
                    Outcome::Pass => println!("PASS {}", report.name),
                    Outcome::Fail => {
                        println!("FAIL {}", report.name);
                        for a in &report.assertions {
                            if a.outcome != Outcome::Pass {
                                println!("  {} {}: {}", a.kind, a.pin, a.detail);
                            }
                        }
                        status = 1;
                    }
                    Outcome::Inconclusive => {
                        println!("INCONCLUSIVE {}", report.name);
                        status = 1;
                    }
                }
                reports.push(report);
            }
            if let Some(j) = junit {
                write_junit(j, &reports)?;
            }
            Ok(status)
        }
    }
}

fn collect_scenarios(path: &Path) -> Result<Vec<PathBuf>> {
    if path.is_file() {
        return Ok(vec![path.to_path_buf()]);
    }
    let mut out = Vec::new();
    for entry in std::fs::read_dir(path)? {
        let entry = entry?;
        let p = entry.path();
        if p.extension().and_then(|e| e.to_str()) == Some("yaml")
            || p.extension().and_then(|e| e.to_str()) == Some("yml")
        {
            out.push(p);
        }
    }
    out.sort();
    if out.is_empty() {
        bail!("no YAML scenarios in {}", path.display());
    }
    Ok(out)
}

async fn qmp_cmd(qmp: Option<&Path>, cmd: cli::QmpCmd) -> Result<()> {
    let path = qmp.ok_or_else(|| anyhow::anyhow!("--qmp PATH is required for qmp commands"))?;
    let mut q = Qmp::connect(path).await?;
    match cmd {
        cli::QmpCmd::Status => println!("{}", q.query_status().await?),
        cli::QmpCmd::Reset => q.system_reset().await?,
        cli::QmpCmd::Cont => q.cont().await?,
        cli::QmpCmd::Quit => q.quit().await?,
    }
    Ok(())
}

fn obs_json(o: &qsi_protocol::Observe) -> serde_json::Value {
    serde_json::json!({
        "t": o.t,
        "seq": o.seq,
        "id": o.id,
        "value": o.value,
        "net": o.net,
        "pad": o.pad,
        "uv": o.uv.map(|v| v.get()),
        "direction": o.direction,
        "function": o.function,
        "cause": o.cause,
        "contention": o.contention,
        "fault": o.fault,
        "adc": o.adc.iter().map(|a| serde_json::json!({
            "input": a.input,
            "code": a.code,
            "bits": a.bits,
            "vref_uv": a.vref_uv,
            "undefined": a.undefined,
        })).collect::<Vec<_>>(),
    })
}
