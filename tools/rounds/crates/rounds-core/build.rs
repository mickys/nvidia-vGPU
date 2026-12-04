use std::path::Path;

fn main() {
    println!("cargo:rerun-if-changed=build.rs");
    println!("cargo:rustc-check-cfg=cfg(host_wineserver)");
    if std::env::var("CARGO_CFG_TARGET_OS").as_deref() == Ok("linux") {
        let server = Path::new("/usr/bin/wineserver");
        println!("cargo:rerun-if-changed=/usr/bin");
        if server.is_file() {
            println!("cargo:rerun-if-changed={}", server.display());
            println!("cargo:rustc-cfg=host_wineserver");
        }
    }
}
