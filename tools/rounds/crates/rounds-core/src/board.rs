use crate::{exchange::process, state::utc_now};
use serde::Serialize;
use serde_json::Value;
use std::io;
use std::path::PathBuf;
use std::process::Command;
use std::time::Duration;

pub trait Board {
    fn card_column(&self, card: u32) -> Result<CardRead, BoardError>;
}

#[derive(Serialize)]
pub struct CardRead {
    pub card: u32,
    pub column: String,
    pub read_utc: String,
}

#[derive(Debug)]
pub enum BoardError {
    Exit { code: i32, stderr: String },
    Timeout,
    Unparsable { detail: String },
}

impl BoardError {
    pub(crate) fn detail(&self) -> (&'static str, String) {
        match self {
            Self::Exit { code, stderr } => ("exit", format!("{code}: {stderr}")),
            Self::Timeout => ("timeout", "60 s".into()),
            Self::Unparsable { detail } => ("unparsable", detail.clone()),
        }
    }
}

#[derive(serde::Deserialize)]
pub struct T3KbBoard {
    t3kb: PathBuf,
    board: String,
    board_id: String,
    thread_id: String,
    cwd: PathBuf,
}

impl Board for T3KbBoard {
    fn card_column(&self, card: u32) -> Result<CardRead, BoardError> {
        let invalid = |detail| BoardError::Unparsable { detail };
        let valid_id = self.board_id.split('-').map(str::len).eq([8, 4, 4, 4, 12])
            && self
                .board_id
                .bytes()
                .all(|byte| byte == b'-' || byte.is_ascii_hexdigit());
        if self.board != "thread" || !valid_id || self.thread_id.trim().is_empty() {
            return Err(invalid("invalid thread board config".into()));
        }
        let mut command = Command::new(&self.t3kb);
        command
            .env_clear()
            .envs(std::env::var_os("HOME").map(|home| ("HOME", home)))
            .env("PATH", "/usr/local/bin:/usr/bin:/bin")
            .env("T3_KB_THREAD", &self.thread_id)
            .arg("kb_get_card")
            .arg(format!("card={card}"))
            .arg(format!("thread_id={}", self.thread_id))
            .arg(format!("cwd={}", self.cwd.display()));
        let response =
            process::run(command, vec!["kb_get_card".into()], b"", Duration::from_secs(60)).map_err(|error| {
                if error.kind() == io::ErrorKind::TimedOut {
                    BoardError::Timeout
                } else {
                    invalid(error.to_string())
                }
            })?;
        if response.exit != Some(0) {
            return Err(BoardError::Exit {
                code: response.exit.unwrap_or(-1),
                stderr: response.stderr.unwrap_or_default(),
            });
        }
        parse_reply(response.stdout.as_deref().unwrap_or_default(), card, &self.board_id)
    }
}

fn parse_reply(stdout: &str, card: u32, board_id: &str) -> Result<CardRead, BoardError> {
    let invalid = |detail| BoardError::Unparsable { detail };
    let reply: Value = serde_json::from_str(stdout).map_err(|error| invalid(error.to_string()))?;
    let kind = reply.pointer("/board/kind").and_then(Value::as_str).unwrap_or_default();
    let id = reply.pointer("/board/id").and_then(Value::as_str).unwrap_or_default();
    if kind != "thread" || id != board_id {
        return Err(invalid(format!("wrong board {kind} {id}")));
    }
    let number = reply
        .get("number")
        .or_else(|| reply.pointer("/card/number"))
        .and_then(Value::as_u64);
    if number != Some(u64::from(card)) {
        return Err(invalid(format!("wrong card {number:?}")));
    }
    let column = reply
        .get("column")
        .or_else(|| reply.pointer("/card/column"))
        .and_then(Value::as_str)
        .filter(|column| !column.trim().is_empty())
        .ok_or_else(|| invalid("missing card column".into()))?;
    Ok(CardRead {
        card,
        column: column.into(),
        read_utc: utc_now(),
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn checks_board_and_card_and_accepts_unknown_fields() {
        let reply =
            r#"{"card":{"number":457,"column":"done","extra":3},"board":{"kind":"thread","id":"id"},"extra":true}"#;
        assert_eq!(parse_reply(reply, 457, "id").unwrap().column, "done");
        assert!(parse_reply(reply, 458, "id").is_err());
        assert!(parse_reply(reply, 457, "other").is_err());
        assert!(parse_reply(&reply.replace("thread", "project"), 457, "id").is_err());
    }
}
