use crate::{
    exchange::process,
    state::{State, invalid, parse_utc_seconds, utc_now},
};
use serde::{Deserialize, Serialize};
use serde_json::Value;
use std::path::PathBuf;
use std::process::Command;
use std::time::{Duration, SystemTime};
use std::{fs, io};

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

#[derive(Clone, Copy, Deserialize, Eq, PartialEq, Serialize)]
#[serde(rename_all = "lowercase")]
pub enum PostState {
    Pending,
    Started,
    Done,
}

#[derive(Deserialize, Serialize)]
pub struct PostRecord {
    pub schema: String,
    pub job_id: String,
    pub card: u32,
    pub result_sha256: String,
    pub comment: PostState,
    pub attachment: PostState,
    pub attempts: u64,
    #[serde(deserialize_with = "crate::result::nullable")]
    pub last_error: Option<String>,
    pub updated_utc: String,
}

const POST_RETRY_WINDOW: Duration = Duration::from_secs(24 * 60 * 60);

fn first_attempt_path(id: &str) -> String {
    format!("state/posts/{id}.first-attempt")
}

impl PostRecord {
    /// Called under the post lock before publishing the first started step.
    pub fn save_first_attempt(&self, state: &State) -> io::Result<()> {
        state.write(first_attempt_path(&self.job_id), utc_now().as_bytes())
    }

    pub fn is_complete(&self) -> bool {
        self.comment == PostState::Done && self.attachment == PostState::Done
    }

    pub fn retry_expired(&self, state: &State, now: SystemTime) -> io::Result<bool> {
        if self.attempts == 0 {
            return Ok(false);
        }
        let first = match fs::read_to_string(state.path(first_attempt_path(&self.job_id))?) {
            Ok(raw) => {
                SystemTime::UNIX_EPOCH
                    + parse_utc_seconds(&raw).ok_or_else(|| invalid("invalid first post attempt timestamp"))?
            }
            Err(err) if err.kind() == io::ErrorKind::NotFound => {
                // Older attempted posts stored the clock on the permanent lock.
                let path = state.path(format!("state/locks/post-{}.lock", self.job_id))?;
                match fs::metadata(path) {
                    Ok(metadata) => metadata.modified()?,
                    Err(err) if err.kind() == io::ErrorKind::NotFound => return Ok(false),
                    Err(err) => return Err(err),
                }
            }
            Err(err) => return Err(err),
        };
        Ok(now.duration_since(first).unwrap_or_default() >= POST_RETRY_WINDOW)
    }

    pub fn pending(doc: &crate::result::Document, card: u32, bytes: &[u8]) -> Self {
        Self {
            schema: "rounds.post/1".into(),
            job_id: doc.job_id.clone(),
            card,
            result_sha256: crate::exchange::stdin_digest(bytes),
            comment: PostState::Pending,
            attachment: PostState::Pending,
            attempts: 0,
            last_error: None,
            updated_utc: utc_now(),
        }
    }
}
