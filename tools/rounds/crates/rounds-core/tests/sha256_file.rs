use std::fs;

#[test]
fn hashes_file_contents() {
    let path = std::env::temp_dir().join(format!("rounds-sha256-{}", std::process::id()));
    let mut file = fs::File::create_new(&path).unwrap();
    let result = std::io::Write::write_all(&mut file, b"abc").and_then(|()| rounds_core::sha256_file(&path));
    drop(file);
    fs::remove_file(path).unwrap();
    assert_eq!(
        result.unwrap(),
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"
    );
}
