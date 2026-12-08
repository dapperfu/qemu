// e200 fork only. Not an upstream QEMU file.

use clap::{Parser, Subcommand};
use std::path::PathBuf;

#[derive(Debug, Parser)]
#[command(
    name = "qemu-sil",
    about = "Laboratory instrument for the e200 SIL harness",
    long_about = "Talks JSON Lines protocol version 2 to the e200-sil-bridge \
chardev. Pin names come from QEMU's READY inventory. e200 fork only."
)]
pub struct Cli {
    /// Unix socket of the harness chardev (pins.sock).
    #[arg(long, global = true, default_value = "/tmp/sil.sock")]
    pub socket: PathBuf,

    /// Optional QMP Unix socket for machine lifecycle.
    #[arg(long, global = true)]
    pub qmp: Option<PathBuf>,

    #[command(subcommand)]
    pub cmd: Command,
}

#[derive(Debug, Subcommand)]
pub enum Command {
    /// Show what READY reported.
    Info,
    #[command(subcommand)]
    Pin(PinCmd),
    #[command(subcommand)]
    Analog(AnalogCmd),
    #[command(subcommand)]
    Fault(FaultCmd),
    Capture(CaptureCmd),
    #[command(subcommand)]
    Generate(GenerateCmd),
    Convert(ConvertCmd),
    #[command(subcommand)]
    Test(TestCmd),
    #[command(subcommand)]
    Qmp(QmpCmd),
}

#[derive(Debug, Subcommand)]
pub enum PinCmd {
    List,
    Get { pin: String },
    Set { pin: String, state: String },
    Release { pin: String },
    /// PIN=state pairs, applied in order with the same virtual time omitted.
    SetMany { assignments: Vec<String> },
    Watch {
        pins: Vec<String>,
        #[arg(long, default_value = "5")]
        seconds: f64,
    },
}

#[derive(Debug, Subcommand)]
pub enum AnalogCmd {
    Set { pin: String, voltage: String },
    Get { pin: String },
}

#[derive(Debug, Subcommand)]
pub enum FaultCmd {
    Inject {
        pin: String,
        #[arg(long = "type")]
        type_: String,
        #[arg(long)]
        at: Option<String>,
        #[arg(long)]
        duration: Option<String>,
        #[arg(long)]
        mv: Option<i64>,
    },
}

#[derive(Debug, Parser)]
pub struct CaptureCmd {
    #[arg(long, default_value = "")]
    pub pins: String,
    #[arg(long)]
    pub all_pins: bool,
    #[arg(long, default_value = "1s")]
    pub duration: String,
    #[arg(long)]
    pub output: PathBuf,
    #[arg(long)]
    pub sample_rate: Option<String>,
    #[arg(long)]
    pub interval: Option<String>,
    #[arg(long)]
    pub lockstep: bool,
    #[arg(long)]
    pub quantum: Option<String>,
}

#[derive(Debug, Subcommand)]
pub enum GenerateCmd {
    Pwm {
        pin: String,
        #[arg(long)]
        frequency: String,
        #[arg(long, default_value = "50%")]
        duty: String,
        #[arg(long, default_value = "1s")]
        duration: String,
    },
    Pulse {
        pin: String,
        #[arg(long)]
        width: String,
        #[arg(long)]
        delay: Option<String>,
    },
    Sine {
        pin: String,
        #[arg(long)]
        offset: String,
        #[arg(long)]
        amplitude: String,
        #[arg(long)]
        frequency: String,
        #[arg(long = "update-interval", default_value = "100us")]
        update_interval: String,
        #[arg(long, default_value = "1s")]
        duration: String,
    },
    Ramp {
        pin: String,
        #[arg(long = "from")]
        from: String,
        #[arg(long = "to")]
        to: String,
        #[arg(long)]
        duration: String,
        #[arg(long = "update-interval", default_value = "100us")]
        update_interval: String,
    },
}

#[derive(Debug, Parser)]
pub struct ConvertCmd {
    pub input: PathBuf,
    #[arg(long)]
    pub output: PathBuf,
    #[arg(long)]
    pub sample_rate: Option<String>,
}

#[derive(Debug, Subcommand)]
pub enum TestCmd {
    Run {
        path: PathBuf,
        #[arg(long)]
        junit: Option<PathBuf>,
        #[arg(long)]
        out_dir: Option<PathBuf>,
    },
}

#[derive(Debug, Subcommand)]
pub enum QmpCmd {
    Status,
    Reset,
    Cont,
    Quit,
}
