/// Version of the NVOS tool.
pub const VERSION: &str = env!("CARGO_PKG_VERSION");

pub mod catalog;

#[cfg(unix)]
pub mod release;

#[cfg(unix)]
pub mod publisher;
