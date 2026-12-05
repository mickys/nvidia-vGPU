//! Statically registered handlers for resources owned by interrupted jobs.

use crate::job::JobRecord;
use crate::result::{Evidence, InfraEvent};
use crate::state::State;
use serde::{Deserialize, Serialize};
use std::io;

#[derive(Clone, Debug, Deserialize, Serialize)]
pub struct Resource {
    pub kind: String,
    pub slot: String,
    pub since_utc: String,
}

pub type QuarantineReason = String;

#[derive(Default)]
pub struct HookOutcome {
    pub keep: bool,
    pub infra_events: Vec<InfraEvent>,
    pub evidence: Vec<Evidence>,
    pub quarantine: Option<QuarantineReason>,
}

pub struct RecoveryCtx<'a> {
    pub(crate) paint: Option<&'a crate::paint::Reconnect>,
    pub(crate) paint_retry: bool,
    pub state: &'a State,
    pub quarantine: Option<QuarantineReason>,
}

pub trait RecoveryHook: Send + Sync {
    fn kind(&self) -> &'static str;
    fn recover(&self, job: &JobRecord, res: &Resource, ctx: &mut RecoveryCtx<'_>) -> io::Result<HookOutcome>;
}

#[derive(Default)]
pub struct Registry {
    hooks: Vec<Box<dyn RecoveryHook>>,
    pub(crate) paint: Option<Box<crate::paint::Reconnect>>,
}

impl Registry {
    pub fn new(hooks: Vec<Box<dyn RecoveryHook>>) -> Self {
        Self { hooks, paint: None }
    }

    pub fn with_paint_reconnect(mut self, reconnect: Box<crate::paint::Reconnect>) -> Self {
        self.paint = Some(reconnect);
        self
    }

    pub(crate) fn ordered<'a>(
        &'a self,
        resources: &'a [Resource],
    ) -> io::Result<Vec<(&'a Resource, &'a dyn RecoveryHook)>> {
        let order = ["runner-session", "host-step", "xid", "slot-lease"];
        let mut hooks = Vec::new();
        for res in resources {
            let hook = self
                .hooks
                .iter()
                .find(|hook| hook.kind() == res.kind)
                .ok_or_else(|| io::Error::other(format!("missing recovery hook for {}", res.kind)))?;
            hooks.push((res, hook.as_ref()));
        }
        hooks.sort_by_key(|(res, _)| order.iter().position(|kind| *kind == res.kind).unwrap_or(order.len()));
        Ok(hooks)
    }
}
