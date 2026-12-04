use super::*;
use std::ffi::OsString;
use std::fs;
use std::path::Path;

pub fn generate(args: &[OsString], driver_ver: &str, epoch: u64) -> io::Result<()> {
    generate_at(Path::new("."), args, driver_ver, epoch)
}

pub(crate) fn generate_at(root: &Path, args: &[OsString], driver_ver: &str, epoch: u64) -> io::Result<()> {
    let options = crate::toolchain::catalog_options(args, driver_ver, epoch)?;
    let invalid = || io::Error::new(io::ErrorKind::InvalidInput, "invalid catalogue argument");
    let string = |index: usize| args[index].to_str().ok_or_else(invalid);
    let output = &args[1];
    let hardware = string(3)?;
    if hardware.split(',').all(str::is_empty) {
        return Err(invalid());
    }
    let mut members = Vec::new();
    for file in &args[8..] {
        let path = root.join(file);
        let filename = path.file_name().and_then(|name| name.to_str()).ok_or_else(invalid)?;
        if !fs::metadata(&path)?.is_file() {
            return Err(invalid());
        }
        let bytes = fs::read(&path)?;
        let ranges = pe_ranges(&bytes);
        let hash = match ranges {
            Some(parts) => sha1(&parts),
            None => sha1(&[&bytes]),
        };
        members.push(Member {
            filename: filename.into(),
            hash,
            pe: ranges.is_some(),
        });
    }
    members.sort_by(|a, b| (&a.hash, a.pe, &a.filename).cmp(&(&b.hash, b.pe, &b.filename)));
    fs::write(
        root.join(output),
        encode(
            &guid_bytes(options[1].to_str().ok_or_else(invalid)?)?,
            options[3].to_str().ok_or_else(invalid)?,
            hardware,
            string(5)?,
            string(7)?,
            &members,
        ),
    )
}

// Match strip-pe-image: omit the checksum, security directory entry and
// certificate table. Preserve other bytes, including any overlay.
fn pe_ranges(bytes: &[u8]) -> Option<[&[u8]; 4]> {
    if !bytes.starts_with(b"MZ") {
        return None;
    }
    let word = |offset: usize| {
        let raw: [u8; 4] = bytes.get(offset..offset + 4)?.try_into().ok()?;
        Some(u32::from_le_bytes(raw) as usize)
    };
    let pe = word(0x3c)?;
    if bytes.get(pe..pe + 2)? != b"PE" {
        return None;
    }
    let security = pe.checked_add(match bytes.get(pe + 0x18..pe + 0x1a)? {
        [0x0b, 0x01] => 0x98,
        [0x0b, 0x02] => 0xa8,
        _ => return None,
    })?;
    let checksum = pe + 0x58;
    let mut cert = word(security)?;
    let size = word(security + 4)?;
    let after_security = security + 8;
    let cert_end = if cert == 0 {
        cert = after_security;
        cert
    } else {
        cert.checked_add(size)?
    };
    Some([
        bytes.get(..checksum)?,
        bytes.get(checksum + 4..security)?,
        bytes.get(after_security..cert)?,
        bytes.get(cert_end..)?,
    ])
}

// SHA-1 is required by the legacy catalogue member format.
fn sha1(parts: &[&[u8]]) -> [u8; 20] {
    let mut state = [0x67452301u32, 0xefcdab89, 0x98badcfe, 0x10325476, 0xc3d2e1f0];
    let len = parts.iter().map(|part| part.len() as u64).sum::<u64>();
    let padding = [0x80];
    let zeros = [0; 64];
    let zero_count = (119 - len % 64) as usize % 64;
    let bit_len = len.wrapping_mul(8).to_be_bytes();
    let tail: [&[u8]; 3] = [&padding, &zeros[..zero_count], &bit_len];
    let mut block = [0; 64];
    let mut used = 0;
    for mut part in parts.iter().chain(&tail).copied() {
        while !part.is_empty() {
            let count = part.len().min(block.len() - used);
            block[used..used + count].copy_from_slice(&part[..count]);
            used += count;
            part = &part[count..];
            if used == block.len() {
                compress(&mut state, &block);
                used = 0;
            }
        }
    }
    let mut hash = [0; 20];
    for (bytes, word) in hash.as_chunks_mut::<4>().0.iter_mut().zip(state) {
        bytes.copy_from_slice(&word.to_be_bytes());
    }
    hash
}

fn compress(state: &mut [u32; 5], block: &[u8; 64]) {
    let mut words = [0u32; 80];
    for (word, bytes) in words.iter_mut().zip(block.as_chunks::<4>().0) {
        *word = u32::from_be_bytes(*bytes);
    }
    for i in 16..80 {
        words[i] = (words[i - 3] ^ words[i - 8] ^ words[i - 14] ^ words[i - 16]).rotate_left(1);
    }
    let [mut a, mut b, mut c, mut d, mut e] = *state;
    for (round, word) in words.into_iter().enumerate() {
        let (f, k) = match round {
            0..20 => ((b & c) | (!b & d), 0x5a827999),
            20..40 => (b ^ c ^ d, 0x6ed9eba1),
            40..60 => ((b & c) | (b & d) | (c & d), 0x8f1bbcdc),
            _ => (b ^ c ^ d, 0xca62c1d6),
        };
        let t = a
            .rotate_left(5)
            .wrapping_add(f)
            .wrapping_add(e)
            .wrapping_add(k)
            .wrapping_add(word);
        [a, b, c, d, e] = [t, a, b.rotate_left(30), c, d];
    }
    for (word, result) in state.iter_mut().zip([a, b, c, d, e]) {
        *word = word.wrapping_add(result);
    }
}
