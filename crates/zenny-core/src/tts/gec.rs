//! `Sec-MS-GEC` request signature for Edge TTS.
//!
//! Derived from edge-tts drm.py (MIT), https://github.com/rany2/edge-tts, and
//! ported line by line from `src/core/edge_gec.cpp` so the existing test
//! vectors keep passing. All arithmetic is wrapping `u32` like the C++ code.

const SHA256_INITIAL: [u32; 8] = [
    0x6A09E667, 0xBB67AE85, 0x3C6EF372, 0xA54FF53A, 0x510E527F, 0x9B05688C, 0x1F83D9AB, 0x5BE0CD19,
];
const SHA256_STATE: [u32; 8] = [
    0xFD9FBEA2, 0x91243CE7, 0xBE499094, 0xCD2E1E0A, 0x6C006F49, 0x04BD35AB, 0xFEB0A7E4, 0x03EFFBD2,
];
const SHA256_SCHEDULE: [u32; 14] = [
    0xEB24BF9E, 0x1558691F, 0xA0C09EE2, 0x0CFA32BA, 0xA622EE8C, 0xD1DD9491, 0xC0DD25A0, 0xF9E70AB6,
    0xF0C31573, 0x7058CE4E, 0x7188E606, 0x00E5AB33, 0xD258B060, 0x72766564,
];
const SHA256_ROUND_CONSTANTS: [u32; 64] = [
    0x428A2F98, 0x71374491, 0xB5C0FBCF, 0xE9B5DBA5, 0x3956C25B, 0x59F111F1, 0x923F82A4, 0xAB1C5ED5,
    0xD807AA98, 0x12835B01, 0x243185BE, 0x550C7DC3, 0x72BE5D74, 0x80DEB1FE, 0x9BDC06A7, 0xC19BF174,
    0xE49B69C1, 0xEFBE4786, 0x0FC19DC6, 0x240CA1CC, 0x2DE92C6F, 0x4A7484AA, 0x5CB0A9DC, 0x76F988DA,
    0x983E5152, 0xA831C66D, 0xB00327C8, 0xBF597FC7, 0xC6E00BF3, 0xD5A79147, 0x06CA6351, 0x14292967,
    0x27B70A85, 0x2E1B2138, 0x4D2C6DFC, 0x53380D13, 0x650A7354, 0x766A0ABB, 0x81C2C92E, 0x92722C85,
    0xA2BFE8A1, 0xA81A664B, 0xC24B8B70, 0xC76C51A3, 0xD192E819, 0xD6990624, 0xF40E3585, 0x106AA070,
    0x19A4C116, 0x1E376C08, 0x2748774C, 0x34B0BCB5, 0x391C0CB3, 0x4ED8AA4A, 0x5B9CCA4F, 0x682E6FF3,
    0x748F82EE, 0x78A5636F, 0x84C87814, 0x8CC70208, 0x90BEFFFA, 0xA4506CEB, 0xBEF9A3F7, 0xC67178F2,
];
const CS_COEFF: [[u32; 2]; 14] = [
    [0xE82E91B1, 0xB32700D0],
    [0x44DE24C6, 0x88DFF51D],
    [0x3BEB65BC, 0x29514038],
    [0xC89C5933, 0xB328CBDF],
    [0x8D1EC211, 0xD405B4D5],
    [0x314EF5D5, 0x26E55F3C],
    [0xE92491B1, 0x607801C6],
    [0xF0A5B9D5, 0x82B2C1FB],
    [0x06064CF3, 0xFA51A3DA],
    [0xDA79FA60, 0x207CC464],
    [0xBED20560, 0x3C3C74F3],
    [0x89F9C9F8, 0xD2D14B61],
    [0x35FA38C6, 0xBB04A2C1],
    [0xCB49E3C6, 0xC5626167],
];

const TRUSTED_CLIENT_TOKEN: &str = "6A5AA1D4EAFF4E9FB37E23D68491D6F4";

fn sigma0(value: u32) -> u32 {
    value.rotate_right(7) ^ value.rotate_right(18) ^ (value >> 3)
}

fn sigma1(value: u32) -> u32 {
    value.rotate_right(17) ^ value.rotate_right(19) ^ (value >> 10)
}

fn expand(words: &mut Vec<u32>, start: usize) {
    for index in start..64 {
        let value = sigma1(words[index - 2])
            .wrapping_add(words[index - 7])
            .wrapping_add(sigma0(words[index - 15]))
            .wrapping_add(words[index - 16]);
        words.push(value);
    }
}

fn rounds(mut state: [u32; 8], words: &[u32], start: usize) -> [u32; 8] {
    let [mut a, mut b, mut c, mut d, mut e, mut f, mut g, mut h] = state;
    for index in start..64 {
        let constant = if start == 14 && index == 14 {
            0xC9DC06A7
        } else {
            SHA256_ROUND_CONSTANTS[index]
        };
        let t1 = h
            .wrapping_add(e.rotate_right(6) ^ e.rotate_right(11) ^ e.rotate_right(25))
            .wrapping_add(g ^ (e & (f ^ g)))
            .wrapping_add(constant)
            .wrapping_add(words[index]);
        let t2 = (a.rotate_right(2) ^ a.rotate_right(13) ^ a.rotate_right(22))
            .wrapping_add((a & b) | (c & (a | b)));
        h = g;
        g = f;
        f = e;
        e = d.wrapping_add(t1);
        d = c;
        c = b;
        b = a;
        a = t1.wrapping_add(t2);
    }
    state = [a, b, c, d, e, f, g, h];
    state
}

fn digest(data: &str) -> [u8; 32] {
    let bytes = data.as_bytes();
    let mut words: Vec<u32> = vec![0; 14];
    words.push((u32::from(bytes[0]) << 16) | (u32::from(bytes[1]) << 8) | u32::from(bytes[2]));
    words.push(
        (u32::from(bytes[3]) << 24)
            | (u32::from(bytes[4]) << 16)
            | (u32::from(bytes[5]) << 8)
            | u32::from(bytes[6]),
    );
    for index in 16..30 {
        let mut value = SHA256_SCHEDULE[index - 16];
        if index - 2 >= 14 {
            value = value
                .wrapping_add(sigma1(words[index - 2]) ^ if index == 16 { 0x000B92C0 } else { 0 });
        }
        if index - 7 >= 14 {
            value = value.wrapping_add(words[index - 7]);
        }
        if index - 15 >= 14 {
            value = value
                .wrapping_add(sigma0(words[index - 15]) ^ if index == 29 { 0x059C0B80 } else { 0 });
        }
        words.push(value);
    }
    words.push(
        sigma1(words[28])
            .wrapping_add(words[23])
            .wrapping_add(sigma0(words[15]))
            .wrapping_add(words[14])
            .wrapping_add(0xC9DC06A7)
            .wrapping_sub(SHA256_ROUND_CONSTANTS[14]),
    );
    expand(&mut words, 31);
    let working = rounds(SHA256_STATE, &words, 14);
    let mut state = [0u32; 8];
    for index in 0..8 {
        state[index] = SHA256_INITIAL[index].wrapping_add(working[index]);
    }

    let mut tail: Vec<u8> = bytes[7..].to_vec();
    tail.push(0x80);
    let total = 57 + bytes.len();
    while !(tail.len() + 8).is_multiple_of(64) {
        tail.push(0);
    }
    let bits = (total as u64) * 8;
    for index in (0..8).rev() {
        tail.push((bits >> (index * 8)) as u8);
    }
    for offset in (0..tail.len()).step_by(64) {
        words.clear();
        for index in 0..16 {
            let chunk = &tail[offset + index * 4..];
            words.push(
                (u32::from(chunk[0]) << 24)
                    | (u32::from(chunk[1]) << 16)
                    | (u32::from(chunk[2]) << 8)
                    | u32::from(chunk[3]),
            );
        }
        expand(&mut words, 16);
        let working = rounds(state, &words, 0);
        for index in 0..8 {
            state[index] = state[index].wrapping_add(working[index]);
        }
    }
    let mut result = [0u8; 32];
    for index in 0..8 {
        for byte in 0..4 {
            result[index * 4 + byte] = (state[index] >> (24 - byte * 8)) as u8;
        }
    }
    result
}

fn le32(bytes: &[u8]) -> u32 {
    u32::from(bytes[0])
        | (u32::from(bytes[1]) << 8)
        | (u32::from(bytes[2]) << 16)
        | (u32::from(bytes[3]) << 24)
}

fn rol(value: u32) -> u32 {
    value.rotate_left(16)
}

fn cs64(data: &str, hash: &[u8; 32]) -> [u32; 2] {
    let a = le32(&hash[0..]) | 1;
    let b = le32(&hash[4..]) | 1;
    let factors = [a.wrapping_mul(0x82893933), b.wrapping_mul(0x82893933)];
    let mut terms = Vec::new();
    let mut offsets = Vec::new();
    for index in 0..14 {
        terms.push(CS_COEFF[index][0].wrapping_mul(factors[index % 2]));
        offsets.push(CS_COEFF[index][1]);
    }
    let mut bytes = vec![0u8];
    bytes.extend_from_slice(data.as_bytes());
    while !bytes.len().is_multiple_of(8) {
        bytes.push(0);
    }
    for index in 0..bytes.len() / 4 {
        let word = le32(&bytes[4 * index..]);
        let mut term = word.wrapping_mul(if index % 2 == 1 { b } else { a });
        let mut offset = rol(word).wrapping_mul(if index % 2 == 1 {
            0xC31713DB
        } else {
            0xEF0569FB
        });
        if index == 0 {
            term = term.wrapping_add(0xF2F90B1Au32.wrapping_mul(factors[0]));
            offset = offset.wrapping_add(0x0B1A0000);
        }
        terms.push(term);
        offsets.push(offset);
    }
    let mut swap_acc = 0u32;
    let mut swap_last = 0u32;
    let mut state = 0u32;
    let mut acc = 0u32;
    let mut index = 0;
    while index < terms.len() {
        let x = terms[index];
        let y = terms[index + 1];
        let mut q = rol(offsets[index].wrapping_add(x)).wrapping_mul(0x76F50F34);
        swap_acc = swap_acc
            .wrapping_add(rol(q).wrapping_mul(0xC3EFEA97))
            .wrapping_add(q);
        q = rol(offsets[index + 1].wrapping_add(y)).wrapping_mul(0x1881CE3C);
        swap_last = rol(q).wrapping_mul(0x35BD1EC9).wrapping_add(q);
        swap_acc = swap_acc.wrapping_add(swap_last);
        state = state.wrapping_mul(a).wrapping_add(x);
        state = rol(state).wrapping_mul(0xCF98B111);
        state = rol(state).wrapping_mul(0x87085B9F);
        state = rol(state).wrapping_mul(0x12CEB96D);
        state = rol(state).wrapping_mul(0x257E1D83);
        acc = acc.wrapping_add(state);
        let mut t = state.wrapping_mul(b).wrapping_add(y);
        t = rol(t).wrapping_mul(0xA27416F5);
        t = rol(t).wrapping_mul(0xD38396FF);
        state = rol(rol(t).wrapping_mul(0x7C932B89)).wrapping_mul(0xBFA49F69);
        acc = acc.wrapping_add(state);
        index += 2;
    }
    [swap_last ^ state, swap_acc ^ acc]
}

/// Computes the `Sec-MS-GEC` query value for `unix_seconds`.
pub fn sec_ms_gec(unix_seconds: i64) -> String {
    let mut seconds = unix_seconds + 11_644_473_600;
    seconds -= seconds.rem_euclid(300);
    let data = format!("{}{}", seconds * 10_000_000, TRUSTED_CLIENT_TOKEN);
    let hash = digest(&data);
    let checksum = cs64(&data, &hash);
    let mut output = String::new();
    for value in checksum {
        for byte in 0..4 {
            output.push_str(&format!("{:02X}", (value >> (byte * 8)) & 255));
        }
    }
    output.push('-');
    for byte in hash {
        output.push_str(&format!("{byte:02X}"));
    }
    output
}

#[cfg(test)]
mod tests {
    use super::sec_ms_gec;

    #[test]
    fn matches_the_cpp_vectors() {
        assert_eq!(
            sec_ms_gec(1_700_000_000),
            "2CD23A2CA0B2595A-F3C846C370E05F9CC83ACC5F995C5F5D87A4D0F14CE8936A0F902E64099E38A2"
        );
        assert_eq!(
            sec_ms_gec(0),
            "52BC7A17B50DFEC9-28C4394775C8751CD2F6859C030C06DB1489ACAB3B3A7651831FC26895177ED6"
        );
        assert_eq!(
            sec_ms_gec(2_000_000_000),
            "2D62557F1142BC5D-FD9C30C68FF194A5EE6B45FEFC5E2BA1D1239F88A90569AB55CFFFAA7799F40E"
        );
    }
}
