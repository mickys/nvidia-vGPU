const TRUST_E_NOSIGNATURE: u32 = 0x800B_0100;

pub(crate) fn member_tag(hash: &[u8]) -> Vec<u16> {
    const HEX: &[u8; 16] = b"0123456789ABCDEF";
    hash.iter()
        .flat_map(|byte| [HEX[usize::from(byte >> 4)], HEX[usize::from(byte & 0xF)]])
        .map(u16::from)
        .chain([0])
        .collect()
}

pub(crate) fn verify_member<T, E>(mut verify: impl FnMut(&str, u32) -> Result<(u32, T), E>) -> Result<(u32, T), E> {
    let result = verify("SHA256", 32)?;
    // The WDDM package signs its catalog with SHA-256, but gencat.sh
    // uses SHA-1 for the PE member digest and the corresponding tag.
    if result.0 == TRUST_E_NOSIGNATURE {
        return verify("SHA1", 20);
    }
    Ok(result)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn retries_the_same_catalog_with_its_sha1_sip_tag() {
        // PE SIP digest of osvgpu-wddm-umd.dll from b0027's qualification artifact.
        let digest = [
            0xd0, 0x6f, 0x77, 0x47, 0xa1, 0xce, 0xc7, 0xc0, 0x6e, 0x45, 0x32, 0x46, 0x47, 0xf2, 0xd1, 0x9f, 0x18, 0x48,
            0x40, 0xe8,
        ];
        let mut calls = Vec::new();
        let result = verify_member(|algorithm, size| {
            calls.push((algorithm.to_owned(), size));
            let (status, signer) = if algorithm == "SHA1" {
                assert_eq!(
                    member_tag(&digest),
                    "D06F7747A1CEC7C06E45324647F2D19F184840E8\0"
                        .encode_utf16()
                        .collect::<Vec<_>>()
                );
                (0, Some("signer"))
            } else {
                (TRUST_E_NOSIGNATURE, None)
            };
            Ok::<_, ()>((status, signer))
        });
        assert_eq!(calls, [("SHA256".into(), 32), ("SHA1".into(), 20)]);
        assert_eq!(result, Ok((0, Some("signer"))));
    }

    #[test]
    fn preserves_every_sha256_result_except_no_signature() {
        for status in [0, 0x800B_0109, 0x800B_010D, 0x8009_6010] {
            let result = verify_member(|algorithm, size| {
                assert_eq!((algorithm, size), ("SHA256", 32));
                Ok::<_, ()>((status, None::<&str>))
            });
            assert_eq!(result, Ok((status, None)));
        }
        let missing = verify_member(|_, _| Ok::<_, ()>((TRUST_E_NOSIGNATURE, None::<&str>)));
        assert_eq!(missing, Ok((TRUST_E_NOSIGNATURE, None)));
    }
}
