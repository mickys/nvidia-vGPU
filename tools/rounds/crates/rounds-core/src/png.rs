//! Deterministic RGB PNG with stored deflate blocks (DESIGN §9.4.8).
use std::io::{self, Write};

pub const MAX_BYTES: u64 = 64 * 1024 * 1024;
const SIGNATURE: &[u8; 8] = b"\x89PNG\r\n\x1a\n";
const BLOCK: usize = 65535;
const IDAT: usize = 1048576;

pub fn encoded_len(width: u32, height: u32) -> Option<u64> {
    if width == 0 || height == 0 {
        return None;
    }
    let raw = (1 + 3 * u128::from(width)) * u128::from(height);
    let zlib = 2 + raw + 5 * raw.div_ceil(BLOCK as u128) + 4;
    (8 + 25 + zlib + 12 * zlib.div_ceil(IDAT as u128) + 12).try_into().ok()
}

fn invalid(message: &'static str) -> io::Error {
    io::Error::new(io::ErrorKind::InvalidData, message)
}

pub fn dimensions(bytes: &[u8]) -> io::Result<(u32, u32)> {
    if bytes.len() < 45
        || !bytes.starts_with(SIGNATURE)
        || &bytes[8..16] != b"\0\0\0\x0dIHDR"
        || &bytes[24..29] != b"\x08\x02\0\0\0"
        || !bytes.ends_with(b"\0\0\0\0IEND\xae\x42\x60\x82")
    {
        return Err(invalid("invalid screenshot PNG header or footer"));
    }
    let width = u32::from_be_bytes(bytes[16..20].try_into().unwrap());
    let height = u32::from_be_bytes(bytes[20..24].try_into().unwrap());
    if encoded_len(width, height) != Some(bytes.len() as u64) || bytes.len() as u64 > MAX_BYTES {
        return Err(invalid("invalid screenshot PNG length"));
    }
    Ok((width, height))
}

pub fn write_bgrx(mut output: impl Write, width: u32, height: u32, bgrx: &[u8]) -> io::Result<()> {
    if !encoded_len(width, height).is_some_and(|size| size <= MAX_BYTES) {
        return Err(invalid("invalid screenshot dimensions or size"));
    }
    if bgrx.len() != width as usize * height as usize * 4 {
        return Err(invalid("incorrect BGRX byte count"));
    }
    let raw_len = (1 + 3 * width as usize) * height as usize;
    let mut zlib = Vec::with_capacity(2 + raw_len + 5 * raw_len.div_ceil(BLOCK) + 4);
    zlib.extend([0x78, 0x01]);
    let raw = bgrx
        .chunks_exact(4 * width as usize)
        .flat_map(|row| std::iter::once(0).chain(row.as_chunks::<4>().0.iter().flat_map(|p| [p[2], p[1], p[0]])));
    let mut remaining = raw_len;
    let mut adler_a = 1u32;
    let mut adler_b = 0u32;
    let mut raw = raw;
    while remaining > 0 {
        let n = remaining.min(BLOCK);
        remaining -= n;
        let length = n as u16;
        zlib.push(u8::from(remaining == 0));
        zlib.extend(length.to_le_bytes());
        zlib.extend((!length).to_le_bytes());
        zlib.extend(raw.by_ref().take(n).inspect(|byte| {
            adler_a = (adler_a + u32::from(*byte)) % 65521;
            adler_b = (adler_b + adler_a) % 65521;
        }));
    }
    zlib.extend(((adler_b << 16) | adler_a).to_be_bytes());

    output.write_all(SIGNATURE)?;
    let mut ihdr = [0; 13];
    ihdr[..4].copy_from_slice(&width.to_be_bytes());
    ihdr[4..8].copy_from_slice(&height.to_be_bytes());
    ihdr[8..10].copy_from_slice(&[8, 2]);
    chunk(&mut output, b"IHDR", &ihdr)?;
    for data in zlib.chunks(IDAT) {
        chunk(&mut output, b"IDAT", data)?;
    }
    chunk(&mut output, b"IEND", &[])
}

fn crc32(bytes: impl IntoIterator<Item = u8>) -> u32 {
    let mut crc = !0u32;
    for byte in bytes {
        crc ^= u32::from(byte);
        for _ in 0..8 {
            crc = (crc >> 1) ^ (0xedb88320 & 0u32.wrapping_sub(crc & 1));
        }
    }
    !crc
}

fn chunk(output: &mut impl Write, kind: &[u8; 4], data: &[u8]) -> io::Result<()> {
    output.write_all(&(data.len() as u32).to_be_bytes())?;
    output.write_all(kind)?;
    output.write_all(data)?;
    output.write_all(&crc32(kind.iter().chain(data).copied()).to_be_bytes())
}

type RgbImage = (usize, usize, Vec<[u8; 3]>);

/// Decode only the RGB PNG format emitted by the console screenshot helper.
pub(crate) fn read_rgb(bytes: &[u8]) -> io::Result<RgbImage> {
    let (width, height) = dimensions(bytes)?;
    let (width, height) = (width as usize, height as usize);
    let corrupt = || invalid("invalid runner screenshot PNG payload");
    let be = |data: &[u8]| u32::from_be_bytes(data.try_into().unwrap());
    if crc32(bytes[12..29].iter().copied()) != be(&bytes[29..33]) {
        return Err(corrupt());
    }
    let mut chunks = &bytes[33..bytes.len() - 12];
    let mut zlib = Vec::new();
    while !chunks.is_empty() {
        let header = chunks.get(..8).ok_or_else(corrupt)?;
        let n = be(&header[..4]) as usize;
        let (chunk, rest) = chunks
            .split_at_checked(n.checked_add(12).ok_or_else(corrupt)?)
            .ok_or_else(corrupt)?;
        if &header[4..] != b"IDAT"
            || n == 0
            || n > IDAT
            || crc32(chunk[4..n + 8].iter().copied()) != be(&chunk[n + 8..])
        {
            return Err(corrupt());
        }
        zlib.extend_from_slice(&chunk[8..n + 8]);
        chunks = rest;
    }
    let mut stream = zlib.strip_prefix(&[0x78, 0x01]).ok_or_else(corrupt)?;
    let stride = 1 + width * 3;
    let mut remaining = stride * height;
    let mut raw = Vec::with_capacity(remaining);
    let mut adler_a = 1u32;
    let mut adler_b = 0u32;
    while remaining > 0 {
        let n = remaining.min(BLOCK);
        remaining -= n;
        let (header, block) = stream.split_at_checked(5).ok_or_else(corrupt)?;
        let (block, rest) = block.split_at_checked(n).ok_or_else(corrupt)?;
        let length = n as u16;
        if header[0] != u8::from(remaining == 0)
            || header[1..3] != length.to_le_bytes()
            || header[3..5] != (!length).to_le_bytes()
        {
            return Err(corrupt());
        }
        for byte in block {
            adler_a = (adler_a + u32::from(*byte)) % 65521;
            adler_b = (adler_b + adler_a) % 65521;
        }
        raw.extend_from_slice(block);
        stream = rest;
    }
    if stream != ((adler_b << 16) | adler_a).to_be_bytes() {
        return Err(corrupt());
    }
    let mut pixels = Vec::with_capacity(width * height);
    for row in raw.chunks_exact(stride) {
        if row[0] != 0 {
            return Err(corrupt());
        }
        pixels.extend_from_slice(row[1..].as_chunks::<3>().0);
    }
    Ok((width, height, pixels))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn exact_screenshot_sizes() {
        assert_eq!(encoded_len(1920, 1080), Some(6_222_478));
        assert_eq!(encoded_len(3840, 2160), Some(24_887_599));
        assert_eq!(encoded_len(4096, 4096), Some(50_340_228));
        assert!(encoded_len(8192, 8192).unwrap() > MAX_BYTES);
        assert_eq!(encoded_len(u32::MAX, u32::MAX), None);
    }

    #[test]
    fn rgb_png_is_deterministic_and_checks_shape() {
        let pixels = [0x33, 0x22, 0x11, 0xff];
        let mut png = Vec::new();
        write_bgrx(&mut png, 1, 1, &pixels).unwrap();
        assert_eq!(dimensions(&png).unwrap(), (1, 1));
        // Stored block header, LEN/NLEN, filter, RGB, Adler-32.
        assert_eq!(
            &png[41..56],
            &[0x78, 1, 1, 4, 0, 251, 255, 0, 0x11, 0x22, 0x33, 0, 0xae, 0, 0x67]
        );
        let mut again = Vec::new();
        write_bgrx(&mut again, 1, 1, &pixels).unwrap();
        assert_eq!(png, again);
        png.pop();
        assert!(dimensions(&png).is_err());
    }
}
