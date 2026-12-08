//! Verify the 64x64 RGBA8 scissor probe readback.
const RED: [u8; 4] = [255, 0, 0, 255];
const BLUE: [u8; 4] = [0, 0, 255, 255];

pub fn verify(data: &[u8], pitch: usize) -> Result<(), String> {
    if pitch < 256 || pitch.checked_mul(64) != Some(data.len()) {
        return Err("invalid row pitch or byte length".into());
    }
    for (y, row) in data.chunks_exact(pitch).enumerate() {
        for (x, pixel) in row[..256].as_chunks::<4>().0.iter().enumerate() {
            let expected = if (12..44).contains(&x) && (10..38).contains(&y) {
                RED
            } else {
                BLUE
            };
            if *pixel != expected {
                return Err(format!("pixel ({x},{y}): {pixel:02x?} != {expected:02x?}"));
            }
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn padded_pitch_and_boundary_negatives() {
        let pitch = 320;
        let mut data = vec![0xa5; pitch * 64];
        for (y, row) in data.chunks_exact_mut(pitch).enumerate() {
            for (x, pixel) in row[..256].as_chunks_mut::<4>().0.iter_mut().enumerate() {
                pixel.copy_from_slice(if (10..=37).contains(&y) && (12..=43).contains(&x) {
                    &RED
                } else {
                    &BLUE
                });
            }
        }
        assert_eq!(verify(&data, pitch), Ok(()));
        for (x, y) in [(12, 10), (43, 37), (44, 37), (11, 10)] {
            let offset = y * pitch + x * 4;
            data[offset] ^= 1;
            assert!(verify(&data, pitch).is_err());
            data[offset] ^= 1;
        }
        assert!(verify(&data, 255).is_err());
        assert!(verify(&data, usize::MAX).is_err());
    }
}
