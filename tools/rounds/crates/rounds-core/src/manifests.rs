//! Library checks for the gate's manifests suite.

use crate::profile::{Error, Profiles};
use std::path::Path;

/// Validate the checked-in profiles and their switch declarations.
pub fn check_profiles(windrivers: &Path) -> Result<(), Error> {
    Profiles::load(windrivers).map(|_| ())
}
