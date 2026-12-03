//! Runner transport frames (DESIGN §9.2).

use serde_json::Value;
use std::io::{self, Read, Write};

pub const MAX_FRAME_LEN: usize = 1024 * 1024;
const DATA_HEADER_LEN: usize = 1 + 8 + 4;

#[derive(Debug, PartialEq, Eq)]
pub enum Frame {
    Request(Value),
    Response(Value),
    Data {
        request_id: u64,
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
            1 => Self::Request(decode_object(&body[1..])?),
            2 => Self::Response(decode_object(&body[1..])?),
            3 if body.len() >= DATA_HEADER_LEN => Self::Data {
                request_id: u64::from_le_bytes(body[1..9].try_into().unwrap()),
                sequence: u32::from_le_bytes(body[9..13].try_into().unwrap()),
                bytes: body.split_off(DATA_HEADER_LEN),
            },
            3 => return Err(invalid("incomplete data frame header")),
            4 => Self::Event(decode_object(&body[1..])?),
            _ => return Err(invalid("unknown frame type")),
        };
        Ok(Some(frame))
    }

    pub fn write(&self, mut writer: impl Write) -> io::Result<()> {
        match self {
            Self::Data {
                request_id,
                sequence,
                bytes,
            } => {
                if bytes.len() > MAX_FRAME_LEN - DATA_HEADER_LEN {
                    return Err(invalid("data frame too large"));
                }
                write_header(&mut writer, DATA_HEADER_LEN + bytes.len(), 3)?;
                writer.write_all(&request_id.to_le_bytes())?;
                writer.write_all(&sequence.to_le_bytes())?;
                writer.write_all(bytes)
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

fn decode_object(bytes: &[u8]) -> io::Result<Value> {
    let value: Value =
        serde_json::from_slice(bytes).map_err(|error| io::Error::new(io::ErrorKind::InvalidData, error))?;
    if !value.is_object() {
        return Err(invalid("JSON frame must contain an object"));
    }
    Ok(value)
}

fn write_object(mut writer: impl Write, kind: u8, value: &Value) -> io::Result<()> {
    if !value.is_object() {
        return Err(invalid("JSON frame must contain an object"));
    }
    let bytes = serde_json::to_vec(value).map_err(io::Error::other)?;
    if bytes.len() >= MAX_FRAME_LEN {
        return Err(invalid("JSON frame too large"));
    }
    write_header(&mut writer, bytes.len() + 1, kind)?;
    writer.write_all(&bytes)
}

fn write_header(mut writer: impl Write, length: usize, kind: u8) -> io::Result<()> {
    writer.write_all(&(length as u32).to_le_bytes())?;
    writer.write_all(&[kind])
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;

    #[test]
    fn round_trips_consecutive_frames() {
        let frames = [
            Frame::Request(json!({"id": 1, "op": "exec"})),
            Frame::Event(json!({})),
            Frame::Data {
                request_id: 1,
                sequence: 0,
                bytes: vec![0, 0xff],
            },
            Frame::Response(json!({"id": 1, "result": {"exit_code": 0xc0000005_u32}})),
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
            sequence: 0x0c0b0a09,
            bytes: vec![0xfe],
        };
        let expected = [14, 0, 0, 0, 3, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 0xfe];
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
        for wire in [
            &b"\x01"[..],
            b"\x02\0\0\0\x01",
            b"\x01\0\0\0\x03",
            b"\x01\0\0\0\x05",
            b"\x02\0\0\0\x01\xff",
            b"\x03\0\0\0\x02[]",
        ] {
            assert!(Frame::read(wire).is_err(), "{wire:?}");
        }
    }

    #[test]
    fn checks_data_limit_before_writing() {
        for extra in [0, 1] {
            let frame = Frame::Data {
                request_id: 0,
                sequence: 0,
                bytes: vec![0; MAX_FRAME_LEN - DATA_HEADER_LEN + extra],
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
