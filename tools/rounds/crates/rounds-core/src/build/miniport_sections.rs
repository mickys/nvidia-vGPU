use std::io;

use crate::state::invalid;

const SECTION_SIZE: usize = 40;
const MEMORY_ACCESS: u32 = 0xe000_0000;

/// Require execute, read or write permission on every nonempty miniport PE section.
pub fn check_miniport_sections(image: &[u8]) -> io::Result<()> {
    if !image.starts_with(b"MZ") {
        return Err(invalid("missing DOS signature"));
    }
    let pe_offset = image.get(0x3c..0x40).ok_or_else(|| invalid("truncated DOS header"))?;
    let pe_offset = word(pe_offset) as usize;
    let pe = image
        .get(pe_offset..)
        .filter(|pe| pe.starts_with(b"PE\0\0"))
        .ok_or_else(|| invalid("missing PE signature"))?;
    let coff = pe.get(..24).ok_or_else(|| invalid("truncated COFF header"))?;
    let count = u16::from_le_bytes([coff[6], coff[7]]) as usize;
    let start = 24 + u16::from_le_bytes([coff[20], coff[21]]) as usize;
    let table = pe
        .get(start..start + count * SECTION_SIZE)
        .filter(|_| count != 0)
        .ok_or_else(|| invalid("invalid section table"))?;

    for section in table.as_chunks::<SECTION_SIZE>().0 {
        let virtual_size = word(&section[8..12]);
        let raw_size = word(&section[16..20]);
        let characteristics = word(&section[36..40]);
        if (virtual_size != 0 || raw_size != 0) && characteristics & MEMORY_ACCESS == 0 {
            let name = &section[..8];
            let end = name.iter().rposition(|&byte| byte != 0).map_or(0, |index| index + 1);
            let name: String = name[..end]
                .iter()
                .map(|&byte| if byte.is_ascii() { char::from(byte) } else { '\u{fffd}' })
                .collect();
            let rva = word(&section[12..16]);
            return Err(invalid(format!(
                "section {name} at RVA {rva:#x} has no memory access flags"
            )));
        }
    }
    Ok(())
}

fn word(bytes: &[u8]) -> u32 {
    u32::from_le_bytes(bytes.try_into().expect("four-byte PE field"))
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde::Deserialize;

    #[derive(Deserialize)]
    struct Case {
        case: String,
        image_hex: String,
        error: Option<String>,
    }

    #[test]
    fn replays_legacy_section_checker() {
        let cases: Vec<Case> =
            serde_json::from_str(include_str!("../../../../tests/fixtures/build/miniport-sections.json")).unwrap();
        for case in cases {
            let image: Vec<_> = (0..case.image_hex.len())
                .step_by(2)
                .map(|offset| u8::from_str_radix(&case.image_hex[offset..offset + 2], 16).unwrap())
                .collect();
            let error = check_miniport_sections(&image).err().map(|error| error.to_string());
            assert_eq!(error, case.error, "{}", case.case);
        }
    }
}
