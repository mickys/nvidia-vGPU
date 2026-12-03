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
    pub infra_events: Vec<InfraEvent>,
    pub evidence: Vec<Evidence>,
    pub quarantine: Option<QuarantineReason>,
}

pub struct RecoveryCtx<'a> {
    pub state: &'a State,
    pub quarantine: Option<QuarantineReason>,
}

pub trait RecoveryHook: Send + Sync {
    fn kind(&self) -> &'static str;
    fn recover(&self, job: &JobRecord, res: &Resource, ctx: &mut RecoveryCtx<'_>) -> io::Result<HookOutcome>;
}

#[derive(Default)]
pub struct Registry(Vec<Box<dyn RecoveryHook>>);

impl Registry {
    pub fn new(hooks: Vec<Box<dyn RecoveryHook>>) -> Self {
        Self(hooks)
    }

    pub(crate) fn ordered<'a>(
        &'a self,
        resources: &'a [Resource],
    ) -> io::Result<Vec<(&'a Resource, &'a dyn RecoveryHook)>> {
        let order = ["runner-session", "host-step", "xid", "slot-lease"];
        let mut hooks = Vec::new();
        for res in resources {
            let hook = self
                .0
                .iter()
                .find(|hook| hook.kind() == res.kind)
                .ok_or_else(|| io::Error::other(format!("missing recovery hook for {}", res.kind)))?;
            hooks.push((res, hook.as_ref()));
        }
        hooks.sort_by_key(|(res, _)| order.iter().position(|kind| *kind == res.kind).unwrap_or(order.len()));
        Ok(hooks)
    }
}
