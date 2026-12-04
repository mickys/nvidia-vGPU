//! Integration point for the gate's default-profile comparison.

use crate::build::Config;
use crate::job::{Job, WineStop};
use std::io;
use std::path::PathBuf;

pub use crate::build::{DefaultUnchanged, Difference};

pub const DEFAULT_UNCHANGED_LOG: &str = "evidence/gate/default-unchanged/log.txt";

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Side {
    Base,
    Candidate,
}

impl Side {
    pub(crate) fn label(self) -> &'static str {
        match self {
            Self::Base => "base",
            Self::Candidate => "candidate",
        }
    }
}

pub enum DefaultUnchangedOutcome {
    Compared(DefaultUnchanged),
    BuildFailed { side: Side, log: PathBuf },
    MissingDefault { side: Side },
}

#[derive(Debug)]
pub enum HookError {
    Unavailable,
    WineStop(WineStop),
    Io(io::Error),
}

impl From<io::Error> for HookError {
    fn from(error: io::Error) -> Self {
        Self::Io(error)
    }
}

pub fn default_unchanged(
    job: &mut Job<'_>,
    build: &Config<'_>,
    base_tree: &str,
    tree: &str,
    declared_gated: bool,
) -> Result<DefaultUnchangedOutcome, HookError> {
    crate::build::default_unchanged(job, build, base_tree, tree, declared_gated)
}
