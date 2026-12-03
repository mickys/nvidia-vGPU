//! Runner transport frames (DESIGN §9.2).

use serde::de::{self, MapAccess, SeqAccess, Visitor};
use serde::{Deserialize, Deserializer};
use serde_json::{Map, Value};
use std::fmt;
use std::io::{self, Read, Write};

pub const MAX_FRAME_LEN: usize = 1024 * 1024;
pub const DATA_HEADER_LEN: usize = 1 + 8 + 1 + 4;
pub const MAX_DATA_PAYLOAD: usize = MAX_FRAME_LEN - DATA_HEADER_LEN;
pub const SCHEMA: &str = "rounds.runner/1";

#[derive(Debug, PartialEq, Eq)]
pub enum Frame {
    Request(Value),
    Response(Value),
    Data {
        request_id: u64,
        stream: u8,
        sequence: u32,
        bytes: Vec<u8>,
    },
    Event(Value),
}

impl Frame {
    /// Returns None only for EOF at a frame boundary.
    pub fn read(mut reader: impl Read) -> io::Result<Option<Self>> {
        let mut length = [0; 4];
        if let Err(error) = reader.read_exact(&mut length[..1]) {
            if error.kind() != io::ErrorKind::UnexpectedEof {
                return Err(error);
            }
            return Ok(None);
        }
        reader.read_exact(&mut length[1..])?;
        let length = u32::from_le_bytes(length) as usize;
        if !(1..=MAX_FRAME_LEN).contains(&length) {
            return Err(invalid("invalid frame length"));
        }
        let mut body = vec![0; length];
        reader.read_exact(&mut body)?;
        let frame = match body[0] {
            1 => Self::Request(decode_object(body[0], &body[1..])?),
            2 => Self::Response(decode_object(body[0], &body[1..])?),
            3 if body.len() >= DATA_HEADER_LEN && body[9] <= 3 => Self::Data {
                request_id: u64::from_le_bytes(body[1..9].try_into().unwrap()),
                stream: body[9],
                sequence: u32::from_le_bytes(body[10..14].try_into().unwrap()),
                bytes: body.split_off(DATA_HEADER_LEN),
            },
            3 => return Err(invalid("invalid data frame header")),
            4 => Self::Event(decode_object(body[0], &body[1..])?),
            _ => return Err(invalid("unknown frame type")),
        };
        Ok(Some(frame))
    }

    pub fn write(&self, mut writer: impl Write) -> io::Result<()> {
        match self {
            Self::Data {
                request_id,
                stream,
                sequence,
                bytes,
            } => {
                if bytes.len() > MAX_DATA_PAYLOAD {
                    return Err(invalid("data frame too large"));
                }
                if *stream > 3 {
                    return Err(invalid("invalid stream"));
                }
                let mut wire = frame_buffer(DATA_HEADER_LEN + bytes.len(), 3);
                wire.extend_from_slice(&request_id.to_le_bytes());
                wire.push(*stream);
                wire.extend_from_slice(&sequence.to_le_bytes());
                wire.extend_from_slice(bytes);
                writer.write_all(&wire)
            }
            Self::Request(value) => write_object(writer, 1, value),
            Self::Response(value) => write_object(writer, 2, value),
            Self::Event(value) => write_object(writer, 4, value),
        }
    }
}

fn invalid(message: &'static str) -> io::Error {
    io::Error::new(io::ErrorKind::InvalidData, message)
}

// serde_json's default Value map silently overwrites duplicate keys. Visit each
// object before inserting so duplicate keys are rejected even inside arrays.
struct UniqueValue(Value);

impl<'de> Deserialize<'de> for UniqueValue {
    fn deserialize<D: Deserializer<'de>>(deserializer: D) -> Result<Self, D::Error> {
        struct UniqueVisitor;

        impl<'de> Visitor<'de> for UniqueVisitor {
            type Value = UniqueValue;

            fn expecting(&self, formatter: &mut fmt::Formatter<'_>) -> fmt::Result {
                formatter.write_str("JSON without duplicate keys")
            }

            fn visit_map<A: MapAccess<'de>>(self, mut access: A) -> Result<Self::Value, A::Error> {
                let mut object = Map::new();
                while let Some((key, UniqueValue(value))) = access.next_entry()? {
                    if object.insert(key, value).is_some() {
                        return Err(de::Error::custom("duplicate JSON key"));
                    }
                }
                Ok(UniqueValue(Value::Object(object)))
            }

            fn visit_seq<A: SeqAccess<'de>>(self, mut access: A) -> Result<Self::Value, A::Error> {
                let mut values = Vec::new();
                while let Some(UniqueValue(value)) = access.next_element()? {
                    values.push(value);
                }
                Ok(UniqueValue(Value::Array(values)))
            }

            fn visit_bool<E: de::Error>(self, value: bool) -> Result<Self::Value, E> {
                Ok(UniqueValue(value.into()))
            }

            fn visit_i64<E: de::Error>(self, value: i64) -> Result<Self::Value, E> {
                Ok(UniqueValue(value.into()))
            }

            fn visit_u64<E: de::Error>(self, value: u64) -> Result<Self::Value, E> {
                Ok(UniqueValue(value.into()))
            }

            fn visit_f64<E: de::Error>(self, value: f64) -> Result<Self::Value, E> {
                Ok(UniqueValue(value.into()))
            }

            fn visit_str<E: de::Error>(self, value: &str) -> Result<Self::Value, E> {
                Ok(UniqueValue(value.into()))
            }

            fn visit_unit<E: de::Error>(self) -> Result<Self::Value, E> {
                Ok(UniqueValue(Value::Null))
            }
        }

        deserializer.deserialize_any(UniqueVisitor)
    }
}

fn validate_object(kind: u8, value: &Value) -> io::Result<()> {
    if !value.is_object() {
        return Err(invalid("JSON frame must contain an object"));
    }
    validate_schema(kind, value)?;
    match value.get("id") {
        Some(id) if id.is_u64() || (kind == 4 && id.is_null()) => Ok(()),
        _ => Err(invalid("invalid message id")),
    }
}

// Keep the initial hello envelope policy separate from the negotiated schema.
fn validate_schema(kind: u8, value: &Value) -> io::Result<()> {
    let hello = (kind == 1 && value["id"] == 0 && value["op"] == "hello") || (kind == 2 && value["id"] == 0);
    let expected = if hello { hello_schema() } else { SCHEMA };
    if value["schema"] != expected {
        return Err(invalid("invalid runner schema"));
    }
    Ok(())
}

fn hello_schema() -> &'static str {
    "rounds.runner/1"
}

fn decode_object(kind: u8, bytes: &[u8]) -> io::Result<Value> {
    let UniqueValue(value) =
        serde_json::from_slice(bytes).map_err(|error| io::Error::new(io::ErrorKind::InvalidData, error))?;
    validate_object(kind, &value)?;
    Ok(value)
}

fn write_object(mut writer: impl Write, kind: u8, value: &Value) -> io::Result<()> {
    validate_object(kind, value)?;
    let bytes = serde_json::to_vec(value).map_err(io::Error::other)?;
    if bytes.len() >= MAX_FRAME_LEN {
        return Err(invalid("JSON frame too large"));
    }
    let mut wire = frame_buffer(bytes.len() + 1, kind);
    wire.extend_from_slice(&bytes);
    writer.write_all(&wire)
}

fn frame_buffer(length: usize, kind: u8) -> Vec<u8> {
    let mut wire = Vec::with_capacity(length + 4);
    wire.extend_from_slice(&(length as u32).to_le_bytes());
    wire.push(kind);
    wire
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;

    #[test]
    fn round_trips_consecutive_frames() {
        let frames = [
            Frame::Request(json!({"schema": SCHEMA, "id": 1, "op": "exec"})),
            Frame::Event(json!({"schema": SCHEMA, "id": null, "event": "log"})),
            Frame::Data {
                request_id: 1,
                stream: 2,
                sequence: 0,
                bytes: vec![0, 0xff],
            },
            Frame::Response(json!({"schema": SCHEMA, "id": 1, "result": {"exit_code": 0xc0000005_u32}})),
        ];
        let mut wire = Vec::new();
        for frame in &frames {
            frame.write(&mut wire).unwrap();
        }
        let mut reader = wire.as_slice();
        for frame in frames {
            assert_eq!(Frame::read(&mut reader).unwrap(), Some(frame));
        }
        assert_eq!(Frame::read(reader).unwrap(), None);
    }

    #[test]
    fn writes_specified_data_layout() {
        let frame = Frame::Data {
            request_id: 0x0807060504030201,
            stream: 3,
            sequence: 0x0c0b0a09,
            bytes: vec![0xfe],
        };
        let expected = [15, 0, 0, 0, 3, 1, 2, 3, 4, 5, 6, 7, 8, 3, 9, 10, 11, 12, 0xfe];
        let mut wire = Vec::new();
        frame.write(&mut wire).unwrap();
        assert_eq!(wire, expected);
        assert_eq!(Frame::read(&expected[..]).unwrap(), Some(frame));
    }

    #[test]
    fn rejects_invalid_lengths_before_reading_body() {
        for length in [0, MAX_FRAME_LEN as u32 + 1] {
            assert_eq!(
                Frame::read(&length.to_le_bytes()[..]).unwrap_err().kind(),
                io::ErrorKind::InvalidData
            );
        }
    }

    #[test]
    fn rejects_malformed_and_truncated_frames() {
        for wire in [&b"\x01"[..], b"\x02\0\0\0\x01"] {
            assert_eq!(Frame::read(wire).unwrap_err().kind(), io::ErrorKind::UnexpectedEof);
        }
        for wire in [
            &b"\x01\0\0\0\x01"[..],
            b"\x01\0\0\0\x03",
            b"\x02\0\0\0\x03\0",
            b"\x01\0\0\0\x05",
            b"\x02\0\0\0\x01\xff",
            b"\x03\0\0\0\x02[]",
        ] {
            assert_eq!(Frame::read(wire).unwrap_err().kind(), io::ErrorKind::InvalidData);
        }
    }

    #[test]
    fn rejects_v3_data_length_invalid_streams_and_null_ids() {
        for length in 1..DATA_HEADER_LEN {
            let mut wire = frame_buffer(length, 3);
            wire.resize(length + 4, 0);
            assert_eq!(
                Frame::read(wire.as_slice()).unwrap_err().kind(),
                io::ErrorKind::InvalidData
            );
        }
        let mut wire = frame_buffer(DATA_HEADER_LEN, 3);
        wire.resize(DATA_HEADER_LEN + 4, 0);
        wire[4 + 9] = 4;
        assert_eq!(
            Frame::read(wire.as_slice()).unwrap_err().kind(),
            io::ErrorKind::InvalidData
        );
        let mut output = Vec::new();
        let frame = Frame::Data {
            request_id: 1,
            stream: 4,
            sequence: 0,
            bytes: Vec::new(),
        };
        assert_eq!(frame.write(&mut output).unwrap_err().kind(), io::ErrorKind::InvalidData);
        assert!(output.is_empty());
        for kind in [1, 2] {
            let object = br#"{"schema":"rounds.runner/1","id":null}"#;
            let mut wire = frame_buffer(object.len() + 1, kind);
            wire.extend_from_slice(object);
            assert_eq!(
                Frame::read(wire.as_slice()).unwrap_err().kind(),
                io::ErrorKind::InvalidData
            );
        }
    }

    #[test]
    fn rejects_invalid_json_envelopes() {
        for input in [
            r#"{"id":0}"#,
            r#"{"schema":"other","id":0}"#,
            r#"{"schema":"rounds.runner/1","id":18446744073709551616}"#,
            r#"{"schema":"rounds.runner/1","id":-1}"#,
            r#"{"schema":"rounds.runner/1","id":1.0}"#,
            r#"{"schema":"rounds.runner/1","id":0,"id":1}"#,
            r#"{"schema":"rounds.runner/1","id":0,"args":[{"a":1,"\u0061":2}]}"#,
        ] {
            let mut wire = frame_buffer(input.len() + 1, 1);
            wire.extend_from_slice(input.as_bytes());
            assert_eq!(
                Frame::read(wire.as_slice()).unwrap_err().kind(),
                io::ErrorKind::InvalidData
            );
        }
    }

    #[test]
    fn checks_json_limit_before_writing() {
        let mut object = json!({"schema": SCHEMA, "id": 0, "data": ""});
        let overhead = serde_json::to_vec(&object).unwrap().len();
        object["data"] = "x".repeat(MAX_FRAME_LEN - 1 - overhead).into();
        let mut wire = Vec::new();
        let frame = Frame::Request(object.clone());
        frame.write(&mut wire).unwrap();
        assert_eq!(wire.len(), MAX_FRAME_LEN + 4);
        assert_eq!(Frame::read(wire.as_slice()).unwrap(), Some(frame));

        object["data"] = "x".repeat(MAX_FRAME_LEN - overhead).into();
        wire.clear();
        let error = Frame::Request(object).write(&mut wire).unwrap_err();
        assert_eq!(error.kind(), io::ErrorKind::InvalidData);
        assert!(wire.is_empty());
    }

    #[test]
    fn rejects_non_object_before_writing() {
        let mut wire = Vec::new();
        let error = Frame::Response(json!([])).write(&mut wire).unwrap_err();
        assert_eq!(error.to_string(), "JSON frame must contain an object");
        assert!(wire.is_empty());
    }

    #[test]
    fn writes_one_buffer_per_frame() {
        #[derive(Default)]
        struct RecordingWriter(Vec<Vec<u8>>);

        impl Write for RecordingWriter {
            fn write(&mut self, bytes: &[u8]) -> io::Result<usize> {
                self.0.push(bytes.to_vec());
                Ok(bytes.len())
            }

            fn flush(&mut self) -> io::Result<()> {
                Ok(())
            }
        }

        for frame in [
            Frame::Request(json!({"schema": SCHEMA, "id": 0})),
            Frame::Data {
                request_id: 1,
                stream: 3,
                sequence: 0,
                bytes: Vec::new(),
            },
        ] {
            let mut writer = RecordingWriter::default();
            frame.write(&mut writer).unwrap();
            assert_eq!(writer.0.len(), 1);
            assert_eq!(Frame::read(writer.0[0].as_slice()).unwrap(), Some(frame));
        }
    }

    #[test]
    fn checks_data_limit_before_writing() {
        for extra in [0, 1] {
            let frame = Frame::Data {
                request_id: 0,
                stream: 0,
                sequence: 0,
                bytes: vec![0; MAX_DATA_PAYLOAD + extra],
            };
            let mut wire = Vec::new();
            if extra == 0 {
                frame.write(&mut wire).unwrap();
                assert_eq!(wire.len(), MAX_FRAME_LEN + 4);
                assert_eq!(Frame::read(wire.as_slice()).unwrap(), Some(frame));
            } else {
                assert!(frame.write(&mut wire).is_err());
                assert!(wire.is_empty());
            }
        }
    }
}
