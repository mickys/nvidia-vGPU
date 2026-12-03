#[cfg(windows)]
fn main() {
    // The guest service is implemented in PT-19.
}

#[cfg(not(windows))]
fn main() {}
