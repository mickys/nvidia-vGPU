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
    let (allowed, admission) = measured.evaluate(planned, &[], 0);
    Ok(if allowed {
        Decision::Admitted(admission)
    } else if admission.free_gib < 100.0 {
        Decision::Wait("disk")
    } else if admission.cpu_percent + 100.0 * f64::from(planned.cpus) / f64::from(measured.cpus) > 85.0 {
        Decision::Wait("cpu")
    } else {
        Decision::Wait("memory")
    })
}
