use super::*;
use crate::collectors::tests::recordings;
use serde::Deserialize;

#[derive(Deserialize)]
#[serde(untagged)]
enum Case {
    Accepted {
        input: String,
        rc: u8,
    },
    Rejected {
        label: String,
        rc: u8,
        error: String,
        offset: usize,
        remove: usize,
        insert: Vec<u8>,
    },
}

macro_rules! readings {
    ($name:literal) => {
        (
            include_bytes!(concat!(
                "../../../../tests/fixtures/collectors/bc_decode/",
                $name,
                ".bin"
            ))
            .as_slice(),
            include_bytes!(concat!(
                "../../../../tests/fixtures/collectors/bc_decode/",
                $name,
                ".txt"
            ))
            .as_slice(),
        )
    };
}

#[test]
fn self_test() {
    let (clean, _) = readings!("clean");
    for case in recordings(include_str!(
        "../../../../tests/fixtures/collectors/bc_decode/cases.jsonl"
    )) {
        match case {
            Case::Accepted { input, rc } => {
                let (readings, stdout) = match input.as_str() {
                    "clean" => readings!("clean"),
                    "moved" => readings!("moved"),
                    "srgb" => readings!("srgb"),
                    "inexact" => readings!("inexact"),
                    _ => panic!("unknown recorded readings: {input}"),
                };
                let actual = collect(Input { readings }).unwrap();
                assert!(actual.has_both_formats);
                assert_eq!(u8::from(actual.outside != 0), rc, "{input}");
                assert_eq!(actual.legacy_stdout(), stdout, "{input}");
            }
            Case::Rejected {
                label,
                rc,
                error,
                offset,
                remove,
                insert,
            } => {
                let mut readings = clean.to_vec();
                readings.splice(offset..offset + remove, insert);
                assert_eq!(rc, 1, "{label}");
                assert_eq!(collect(Input { readings: &readings }).unwrap_err().0, error, "{label}");
            }
        }
    }
}
