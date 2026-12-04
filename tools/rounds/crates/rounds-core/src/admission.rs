//! One-shot admission on the local host.

use crate::job::Measurement;
use crate::result::{Admission, Bounds};
use crate::state::State;
use std::io;

pub enum Decision {
    Admitted(Admission),
    Wait(&'static str),
}

pub fn check(state: &State, planned: Bounds) -> io::Result<Decision> {
    let measured = Measurement::sample(state.tmp())?;
    let (reason, admission) = measured.evaluate_with_reason(planned, &crate::queue::recent(state)?, 0);
    Ok(match reason {
        Some(reason) => Decision::Wait(reason),
        None => Decision::Admitted(admission),
    })
}
