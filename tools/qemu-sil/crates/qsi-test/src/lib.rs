//! Declarative SIL scenarios for the e200 harness.
//!
//! e200 fork only. Not an upstream QEMU file.

mod assert;
mod junit;
mod scenario;

pub use assert::{evaluate, AssertionResult, Outcome};
pub use junit::write_junit;
pub use scenario::{load_scenario, run_scenario, Scenario, ScenarioError, ScenarioReport};
