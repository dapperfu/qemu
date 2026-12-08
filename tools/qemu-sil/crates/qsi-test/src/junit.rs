// e200 fork only. Not an upstream QEMU file.

use crate::assert::Outcome;
use crate::scenario::ScenarioReport;
use std::fs::File;
use std::io::Write;
use std::path::Path;

pub fn write_junit(path: impl AsRef<Path>, reports: &[ScenarioReport]) -> std::io::Result<()> {
    let mut f = File::create(path)?;
    let tests = reports.len();
    let failures = reports
        .iter()
        .filter(|r| r.outcome == Outcome::Fail)
        .count();
    let errors = reports
        .iter()
        .filter(|r| r.outcome == Outcome::Inconclusive)
        .count();
    writeln!(
        f,
        r#"<?xml version="1.0" encoding="UTF-8"?>"#
    )?;
    writeln!(
        f,
        r#"<testsuite name="qemu-sil" tests="{tests}" failures="{failures}" errors="{errors}">"#
    )?;
    for r in reports {
        let classname = "qsi";
        write!(
            f,
            r#"  <testcase classname="{classname}" name="{}""#,
            xml_escape(&r.name)
        )?;
        match r.outcome {
            Outcome::Pass => writeln!(f, " />")?,
            Outcome::Fail => {
                writeln!(f, ">")?;
                let msg = r
                    .assertions
                    .iter()
                    .filter(|a| a.outcome == Outcome::Fail)
                    .map(|a| format!("{} {}: {}", a.kind, a.pin, a.detail))
                    .collect::<Vec<_>>()
                    .join("; ");
                writeln!(
                    f,
                    r#"    <failure message="{}">{}</failure>"#,
                    xml_escape(&msg),
                    xml_escape(&msg)
                )?;
                writeln!(f, "  </testcase>")?;
            }
            Outcome::Inconclusive => {
                writeln!(f, ">")?;
                writeln!(
                    f,
                    r#"    <error message="inconclusive">capture incomplete</error>"#
                )?;
                writeln!(f, "  </testcase>")?;
            }
        }
    }
    writeln!(f, "</testsuite>")?;
    Ok(())
}

fn xml_escape(s: &str) -> String {
    s.replace('&', "&amp;")
        .replace('<', "&lt;")
        .replace('>', "&gt;")
        .replace('"', "&quot;")
}
