//! Integration point for PT-10's default-profile comparison.

use crate::job::Job;
use serde::Serialize;

#[derive(Debug)]
pub struct Unavailable;

#[derive(Serialize)]
pub struct Difference {
    pub path: String,
    pub base_sha256: String,
    pub candidate_sha256: String,
    pub gated: bool,
}

#[derive(Serialize)]
pub struct DefaultUnchanged {
    pub declared_gated: bool,
    pub differs: Vec<Difference>,
    pub accepted: bool,
}

pub fn default_unchanged(_job: &Job<'_>, _base_tree: &str, _tree: &str) -> Result<DefaultUnchanged, Unavailable> {
    Err(Unavailable)
}
