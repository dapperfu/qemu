// e200 fork only. Not an upstream QEMU file.

//! A small QMP client for machine lifecycle. Pin traffic does not use it.

use serde_json::{json, Value};
use std::path::Path;
use std::time::Duration;
use tokio::io::{AsyncBufReadExt, AsyncWriteExt, BufReader};
use tokio::net::UnixStream;

use crate::Error;

pub struct Qmp {
    write: tokio::net::unix::OwnedWriteHalf,
    read: BufReader<tokio::net::unix::OwnedReadHalf>,
    id: u64,
    timeout: Duration,
}

impl Qmp {
    pub async fn connect(path: &Path) -> Result<Self, Error> {
        let stream = UnixStream::connect(path).await?;
        let (read, write) = stream.into_split();
        let mut qmp = Self {
            write,
            read: BufReader::new(read),
            id: 0,
            timeout: Duration::from_secs(10),
        };
        // The greeting is one JSON line and is not a reply.
        let _greet = qmp.read_line().await?;
        qmp.execute("qmp_capabilities", None).await?;
        Ok(qmp)
    }

    pub async fn execute(&mut self, cmd: &str, arguments: Option<Value>) -> Result<Value, Error> {
        self.id += 1;
        let id = self.id;
        let mut msg = json!({"execute": cmd, "id": id});
        if let Some(args) = arguments {
            msg["arguments"] = args;
        }
        let mut line = serde_json::to_string(&msg).map_err(|e| Error::Message(e.to_string()))?;
        line.push('\n');
        self.write.write_all(line.as_bytes()).await?;
        self.write.flush().await?;
        loop {
            let text = self.read_line().await?;
            let value: Value = serde_json::from_str(&text).map_err(|e| Error::Message(e.to_string()))?;
            if value.get("id").and_then(Value::as_u64) != Some(id) {
                continue;
            }
            if let Some(err) = value.get("error") {
                let desc = err
                    .get("desc")
                    .and_then(Value::as_str)
                    .unwrap_or("QMP error");
                return Err(Error::Message(desc.to_string()));
            }
            return Ok(value.get("return").cloned().unwrap_or(Value::Null));
        }
    }

    pub async fn query_status(&mut self) -> Result<String, Error> {
        let v = self.execute("query-status", None).await?;
        Ok(v.get("status")
            .and_then(Value::as_str)
            .unwrap_or("unknown")
            .to_string())
    }

    pub async fn system_reset(&mut self) -> Result<(), Error> {
        self.execute("system_reset", None).await?;
        Ok(())
    }

    pub async fn cont(&mut self) -> Result<(), Error> {
        self.execute("cont", None).await?;
        Ok(())
    }

    pub async fn quit(&mut self) -> Result<(), Error> {
        // QEMU closes the socket as it exits; either a return or EOF is success.
        match self.execute("quit", None).await {
            Ok(_) => Ok(()),
            Err(Error::Io(e)) if e.kind() == std::io::ErrorKind::UnexpectedEof => Ok(()),
            Err(Error::Closed) => Ok(()),
            Err(e) => Err(e),
        }
    }

    async fn read_line(&mut self) -> Result<String, Error> {
        let mut line = String::new();
        let n = tokio::time::timeout(self.timeout, self.read.read_line(&mut line))
            .await
            .map_err(|_| Error::Timeout)??;
        if n == 0 {
            return Err(Error::Closed);
        }
        Ok(line)
    }
}
