//! Encoder for the legacy Windows catalogue format used by the package recipes.
use std::io;

const SEQUENCE: u8 = 0x30;
const SET: u8 = 0x31;
const EXPLICIT: u8 = 0xa0;
const OCTETS: u8 = 4;
const MICROSOFT: &[u8] = &[0x2b, 6, 1, 4, 1, 0x82, 0x37];

fn element(tag: u8, data: &[u8]) -> Vec<u8> {
    let mut result = vec![tag];
    if data.len() < 128 {
        result.push(data.len() as u8);
    } else {
        let length = data.len().to_be_bytes();
        let start = length.iter().position(|byte| *byte != 0).unwrap();
        result.push(0x80 | (length.len() - start) as u8);
        result.extend_from_slice(&length[start..]);
    }
    result.extend_from_slice(data);
    result
}

fn group(tag: u8, children: impl IntoIterator<Item = Vec<u8>>) -> Vec<u8> {
    element(tag, &children.into_iter().flatten().collect::<Vec<_>>())
}

fn ms_oid(suffix: &[u8]) -> Vec<u8> {
    element(6, &[MICROSOFT, suffix].concat())
}

fn attribute(name: &str, value: &str, container: u8) -> Vec<u8> {
    group(
        SEQUENCE,
        [
            ms_oid(&[12, 2, 1]),
            group(
                container,
                [group(SEQUENCE, [bmp(name), element(2, &[0x10, 1, 0, 1]), text(value)])],
            ),
        ],
    )
}

fn bmp(value: &str) -> Vec<u8> {
    element(
        0x1e,
        &value.encode_utf16().flat_map(u16::to_be_bytes).collect::<Vec<_>>(),
    )
}

fn text(value: &str) -> Vec<u8> {
    element(
        OCTETS,
        &value
            .encode_utf16()
            .chain([0])
            .flat_map(u16::to_le_bytes)
            .collect::<Vec<_>>(),
    )
}

struct Member {
    filename: String,
    hash: [u8; 20],
    pe: bool,
}

impl Member {
    fn hex(&self) -> String {
        use std::fmt::Write as _;
        self.hash.iter().fold(String::with_capacity(40), |mut output, byte| {
            write!(output, "{byte:02X}").unwrap();
            output
        })
    }

    fn encode(&self, os_attribute: &str, pe: bool) -> Vec<u8> {
        let mut link = element(
            0xa2,
            &element(
                0x80,
                &"<<<Obsolete>>>"
                    .encode_utf16()
                    .flat_map(u16::to_be_bytes)
                    .collect::<Vec<_>>(),
            ),
        );
        let class = if pe {
            link = group(SEQUENCE, [element(3, &[5, 0xa0]), element(EXPLICIT, &link)]);
            "{C689AAB8-8E78-11D0-8C47-00C04FC295EE}"
        } else {
            "{DE351A42-8E59-11D0-8C47-00C04FC295EE}"
        };
        let info = group(
            SEQUENCE,
            [
                ms_oid(&[12, 2, 2]),
                group(SET, [group(SEQUENCE, [bmp(class), element(2, &[2, 0])])]),
            ],
        );
        let data = group(
            SEQUENCE,
            [
                ms_oid(&[2, 1, 4]),
                group(
                    SET,
                    [group(
                        SEQUENCE,
                        [
                            group(SEQUENCE, [ms_oid(&[2, 1, if pe { 15 } else { 25 }]), link]),
                            group(
                                SEQUENCE,
                                [
                                    group(SEQUENCE, [element(6, &[0x2b, 14, 3, 2, 26]), element(5, &[])]),
                                    element(OCTETS, &self.hash),
                                ],
                            ),
                        ],
                    )],
                ),
            ],
        );
        let ordered = if pe { [info, data] } else { [data, info] };
        group(
            SEQUENCE,
            [
                text(&self.hex()),
                group(
                    SET,
                    [
                        attribute("OSAttr", os_attribute, SET),
                        attribute("File", &self.filename, SET),
                    ]
                    .into_iter()
                    .chain(ordered),
                ),
            ],
        )
    }
}

fn encode(guid: &[u8], time: &str, hardware: &str, os: &str, os_attribute: &str, members: &[Member]) -> Vec<u8> {
    let mut global = vec![attribute("OS", os, OCTETS)];
    let ids: Vec<_> = hardware.split(',').filter(|id| !id.is_empty()).collect();
    global.extend(
        ids.into_iter()
            .enumerate()
            .rev()
            .map(|(index, id)| attribute(&format!("HWID{}", index + 1), id, OCTETS)),
    );
    // The legacy parser scans backward and carries the PE marker to earlier
    // entries. Preserve that encoding even for a non-PE member before a PE.
    let mut pe = false;
    let mut entries = Vec::with_capacity(members.len());
    for member in members.iter().rev() {
        pe |= member.pe;
        entries.push(member.encode(os_attribute, pe));
    }
    entries.reverse();
    let catalog = group(
        SEQUENCE,
        [
            group(SEQUENCE, [ms_oid(&[12, 1, 1])]),
            element(OCTETS, guid),
            element(0x17, time.as_bytes()),
            group(SEQUENCE, [ms_oid(&[12, 1, 2]), element(5, &[])]),
            group(SEQUENCE, entries),
            group(EXPLICIT, [group(SEQUENCE, global)]),
        ],
    );
    let content = group(
        SEQUENCE,
        [
            element(2, &[1]),
            element(SET, &[]),
            group(SEQUENCE, [ms_oid(&[10, 1]), element(EXPLICIT, &catalog)]),
            element(SET, &[]),
        ],
    );
    group(
        SEQUENCE,
        [
            element(6, &[0x2a, 0x86, 0x48, 0x86, 0xf7, 13, 1, 7, 2]),
            element(EXPLICIT, &content),
        ],
    )
}

fn decode_hex<const N: usize>(text: &str) -> io::Result<[u8; N]> {
    let invalid = || io::Error::new(io::ErrorKind::InvalidInput, "invalid catalogue hex value");
    if text.len() != 2 * N || !text.is_ascii() {
        return Err(invalid());
    }
    let mut result = [0; N];
    for (index, byte) in result.iter_mut().enumerate() {
        *byte = u8::from_str_radix(&text[index * 2..index * 2 + 2], 16).map_err(|_| invalid())?;
    }
    Ok(result)
}

fn guid_bytes(guid: &str) -> io::Result<[u8; 16]> {
    let mut bytes = decode_hex::<16>(&guid.replace('-', ""))?;
    bytes[..4].reverse();
    bytes[4..6].reverse();
    bytes[6..8].reverse();
    Ok(bytes)
}

#[cfg(target_os = "linux")]
mod generate;
#[cfg(target_os = "linux")]
pub use generate::generate;
#[cfg(target_os = "linux")]
pub(crate) use generate::generate_at;

#[cfg(test)]
mod tests {
    use super::*;

    fn check_fixture(record: &str, expected: &[u8]) {
        let args: Vec<_> = record.split_ascii_whitespace().collect();
        let ["-G", guid, "-T", time, "-A", attr, "-O", os, "-h", hardware, files @ ..] = args.as_slice() else {
            panic!("bad legacy fixture");
        };
        let members: Vec<_> = files
            .iter()
            .map(|file| {
                let mut fields = file.split(':');
                Member {
                    filename: fields.next().unwrap().into(),
                    hash: decode_hex(fields.next().unwrap()).unwrap(),
                    pe: fields.next() == Some("PE"),
                }
            })
            .collect();
        let actual = encode(&guid_bytes(guid).unwrap(), time, hardware, os, attr, &members);
        assert_eq!(actual.len(), expected.len(), "catalogue length");
        assert_eq!(
            actual.iter().zip(expected).position(|(a, b)| a != b),
            None,
            "first unequal byte"
        );
    }

    #[test]
    fn legacy_wddm_and_wgl_encoding() {
        check_fixture(
            include_str!("../../../tests/fixtures/catgen/wddm.argv"),
            include_bytes!("../../../tests/fixtures/catgen/osvgpu-wddm.cat.unsigned"),
        );
        check_fixture(
            include_str!("../../../tests/fixtures/catgen/wgl.argv"),
            include_bytes!("../../../tests/fixtures/catgen/osvgpu-wgl.cat.unsigned"),
        );
    }
}
