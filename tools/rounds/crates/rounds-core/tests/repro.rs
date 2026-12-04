use rounds_core::repro::{FileDigest, compare, unsigned_sha256};

#[test]
fn compares_all_paths_independently_of_order() {
    let a = FileDigest {
        path: "out.iso",
        sha256: "iso-a",
        unsigned_sha256: None,
    };
    let b = FileDigest {
        path: "wddm/a.pdb",
        sha256: "pdb",
        unsigned_sha256: None,
    };
    assert!(compare(&[a, b], &[b, a]).unwrap().identical);

    let changed = FileDigest { sha256: "iso-b", ..a };
    let result = compare(&[a, b], &[changed]).unwrap();
    assert_eq!(
        serde_json::to_value(result).unwrap(),
        serde_json::json!({
            "checked": true, "identical": false, "outcome": "different",
            "reason": null, "reason_detail": null,
            "differences": [
                {"path": "out.iso", "sha256_a": "iso-a", "sha256_b": "iso-b",
                 "unsigned_sha256_a": null, "unsigned_sha256_b": null,
                 "masked": false, "masked_sha256_a": null, "masked_sha256_b": null},
                {"path": "wddm/a.pdb", "sha256_a": "pdb", "sha256_b": null,
                 "unsigned_sha256_a": null, "unsigned_sha256_b": null,
                 "masked": false, "masked_sha256_a": null, "masked_sha256_b": null}
            ]
        })
    );
    assert!(compare(&[a, a], &[a]).is_err());
}

#[test]
fn signature_only_changes_fail_repro() {
    let mut image = [0; 280];
    image[..2].copy_from_slice(b"MZ");
    image[0x3c] = 64;
    image[64..68].copy_from_slice(b"PE\0\0");
    image[84] = 160;
    let optional = 88;
    image[optional..optional + 2].copy_from_slice(&[0x0b, 0x02]);
    image[optional + 108] = 5;
    image[optional + 144..optional + 148].copy_from_slice(&256_u32.to_le_bytes());
    image[optional + 148] = 16;

    let diagnostic = unsigned_sha256(&image).unwrap();
    image[optional + 64] = 42;
    image[260] = 42;
    assert_eq!(unsigned_sha256(&image).unwrap(), diagnostic);
    image[279] = 42;
    assert_ne!(unsigned_sha256(&image).unwrap(), diagnostic);
    assert!(unsigned_sha256(&image[..270]).is_none());

    let a = FileDigest {
        path: "wddm/a.sys",
        sha256: "signed-a",
        unsigned_sha256: Some(&diagnostic),
    };
    let b = FileDigest {
        sha256: "signed-b",
        ..a
    };
    let result = compare(&[a], &[b]).unwrap();
    assert!(!result.identical);
    assert_eq!(result.differences[0].unsigned_sha256_a, Some(diagnostic));
    assert_eq!(
        result.differences[0].unsigned_sha256_a,
        result.differences[0].unsigned_sha256_b
    );
}
