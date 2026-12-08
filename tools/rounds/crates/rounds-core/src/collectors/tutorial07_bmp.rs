//! Read fixed-size, top-down 32-bit Tutorial07 BMPs.

#[derive(Debug, PartialEq, Eq)]
pub enum BmpError {
    Size,
    Format,
}

pub fn read_rgb(data: &[u8], size: (usize, usize)) -> Result<Vec<[u8; 3]>, BmpError> {
    let (width, height) = size;
    let bytes = width
        .checked_mul(height)
        .and_then(|pixels| pixels.checked_mul(4))
        .and_then(|bytes| bytes.checked_add(54))
        .ok_or(BmpError::Size)?;
    if data.len() != bytes || !data.starts_with(b"BM") {
        return Err(BmpError::Size);
    }
    if data[2..6] != (bytes as u32).to_le_bytes()
        || data[10..14] != 54u32.to_le_bytes()
        || data[14..18] != 40u32.to_le_bytes()
        || data[18..22] != (width as i32).to_le_bytes()
        || data[22..26] != (-(height as i32)).to_le_bytes()
        || data[26..28] != 1u16.to_le_bytes()
        || data[28..30] != 32u16.to_le_bytes()
        || data[30..34] != [0; 4]
    {
        return Err(BmpError::Format);
    }
    Ok(data[54..]
        .as_chunks::<4>()
        .0
        .iter()
        .map(|p| [p[2], p[1], p[0]])
        .collect())
}
