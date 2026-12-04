//! Replay the public collector API specified by DESIGN §16.8.
use rounds_core::collectors::logon_ddi_trace::{Error, parse_collect, process_of, summarise};
use serde::Deserialize;
use serde_json::Value;

macro_rules! fixture {
    ($name:literal) => {
        include_str!(concat!("../../../tests/fixtures/collectors/logon_ddi_trace/", $name))
    };
}

#[derive(Deserialize)]
struct Trace {
    file: String,
    filename: String,
    crlf: bool,
    identity: (String, u32),
    summary: Value,
}

#[derive(Deserialize)]
struct FaultCase {
    name: String,
    input: String,
    expected: Option<Value>,
}

#[derive(Deserialize)]
struct Recording {
    traces: Vec<Trace>,
    collection: Value,
    log_identities: Vec<(String, u32)>,
    fault_cases: Vec<FaultCase>,
}

fn recording() -> Recording {
    serde_json::from_str(fixture!("entry_point.json")).unwrap()
}

#[test]
fn legacy_and_retained_entry_point_replay() {
    let recording = recording();
    for trace in recording.traces {
        let text = match trace.file.as_str() {
            "synthetic.txt" => fixture!("synthetic.txt"),
            "retained.txt" => fixture!("retained.txt"),
            file => panic!("unexpected trace fixture {file}"),
        };
        let crlf;
        let text = if trace.crlf {
            crlf = text.replace('\n', "\r\n");
            &crlf
        } else {
            text
        };
        assert_eq!(
            process_of(&trace.filename),
            Ok((trace.identity.0.as_str(), trace.identity.1)),
            "{}",
            trace.filename
        );
        assert_eq!(
            serde_json::to_value(summarise(text).unwrap()).unwrap(),
            trace.summary,
            "{}",
            trace.filename
        );
    }

    let collection = parse_collect(fixture!("collect.txt")).unwrap();
    assert_eq!(serde_json::to_value(&collection).unwrap(), recording.collection);
    let identities: Vec<_> = collection.logs.iter().map(|name| process_of(name).unwrap()).collect();
    let expected: Vec<_> = recording
        .log_identities
        .iter()
        .map(|(name, pid)| (name.as_str(), *pid))
        .collect();
    assert_eq!(identities, expected);
}

#[test]
fn legacy_fault_field_separators() {
    for case in recording().fault_cases {
        let actual = parse_collect(&case.input);
        if let Some(expected) = case.expected {
            let actual = actual.unwrap_or_else(|error| panic!("{}: {error:?}", case.name));
            assert_eq!(serde_json::to_value(actual).unwrap(), expected, "{}", case.name);
        } else {
            assert_eq!(actual, Err(Error::ProcessId), "{}", case.name);
        }
    }
}
