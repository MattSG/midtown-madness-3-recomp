//! Checks a disc image before anything is downloaded: the same gate as scripts/extract_disc.py,
//! which explains the hash and does the extraction during the build.
use sha1::Sha1;
use sha2::{Digest, Sha256};
use std::fs::File;
use std::io::{Read, Seek, SeekFrom};
use std::path::Path;

const CODE_SHA256: &str = "9c437324a42a8dbd2d7dd6852969f942ad2da3a6a513196b068db4776bbf8ba4";
/// jge (0x7D) on pressed discs, jmp (0xEB) after an XISO media patch.
const MEDIA_PATCH_VA: usize = 0x87226;
const TESTED_IMAGES: [(&str, &str); 2] = [
    ("52cd998731eb67477b44c49c4152f56c0fc58a56", "Midtown Madness 3 (USA) redump .iso"),
    ("8ed003adaf504883afc980d2888df6125496d044", "Midtown Madness 3 (Europe, Australia) (En,Fr,De,Es,It) XISO"),
];

const SECTOR: u64 = 2048;
const MAGIC: &[u8] = b"MICROSOFT*XBOX*MEDIA";
/// Where known image layouts put the game partition (tools/xiso/xdvdfs.py in xboxrecomp).
const BASES: [u64; 5] = [0, 0xFD90, 0x30600, 0xFD9_0000, 0x1830_0000];

pub struct Image {
    pub sha1: String,
    /// The dump's name, if this project was tested with it.
    pub tested: Option<&'static str>,
}

fn u32_at(data: &[u8], at: usize) -> Option<usize> {
    Some(u32::from_le_bytes(data.get(at..at.checked_add(4)?)?.try_into().ok()?) as usize)
}

fn hex(bytes: &[u8]) -> String {
    bytes.iter().map(|b| format!("{b:02x}")).collect()
}

fn read_at(f: &mut (impl Read + Seek), at: u64, size: u64) -> std::io::Result<Vec<u8>> {
    let mut data = Vec::new();
    f.seek(SeekFrom::Start(at))?;
    f.take(size).read_to_end(&mut data)?;
    Ok(data)
}

/// default.xbe from the root of an XDVDFS image. Directory entries are read linearly in each sector.
fn default_xbe(f: &mut (impl Read + Seek)) -> Result<Vec<u8>, String> {
    let mut found = None;
    for base in BASES {
        let descriptor = read_at(f, base + 32 * SECTOR, SECTOR).map_err(|e| e.to_string())?;
        if descriptor.starts_with(MAGIC) {
            found = Some((base, descriptor));
            break;
        }
    }
    let (base, descriptor) = found.ok_or("This is not an Xbox disc image.")?;
    let truncated = "The disc image is truncated.";
    let root = u32_at(&descriptor, 0x14).ok_or(truncated)? as u64;
    let size = u32_at(&descriptor, 0x18).ok_or(truncated)? as u64;
    let directory = read_at(f, base + root * SECTOR, size).map_err(|e| e.to_string())?;
    for sector in directory.chunks(SECTOR as usize) {
        let mut at = 0;
        while let Some(head) = sector.get(at..at + 14) {
            let length = head[13] as usize;
            let Some(name) = sector.get(at + 14..at + 14 + length) else { break };
            if head[..4] == [0xFF; 4] || length == 0 {
                break;
            }
            if name.eq_ignore_ascii_case(b"default.xbe") {
                let start = u32_at(head, 4).ok_or(truncated)? as u64;
                let size = u32_at(head, 8).ok_or(truncated)? as u64;
                let xbe = read_at(f, base + start * SECTOR, size).map_err(|e| e.to_string())?;
                return if xbe.len() as u64 == size { Ok(xbe) } else { Err(truncated.into()) };
            }
            at = (at + 14 + length + 3) & !3;
        }
    }
    Err("Disc has no default.xbe in the game partition.".into())
}

/// SHA-256 of the sections with the media-check branch normalised, or None for a malformed XBE.
pub fn code_sha256(xbe: &[u8]) -> Option<String> {
    let base = u32_at(xbe, 0x104)?;
    let count = u32_at(xbe, 0x11C)?;
    let table = u32_at(xbe, 0x120)?.checked_sub(base)?;
    let mut hash = Sha256::new();
    for i in 0..count {
        let header = table.checked_add(i.checked_mul(0x38)?)?;
        let (va, raw, size) = (u32_at(xbe, header + 4)?, u32_at(xbe, header + 12)?, u32_at(xbe, header + 16)?);
        let mut data = xbe.get(raw..raw.checked_add(size)?)?.to_vec();
        if let Some(branch) = MEDIA_PATCH_VA.checked_sub(va).and_then(|at| data.get_mut(at))
            && *branch == 0xEB
        {
            *branch = 0x7D;
        }
        hash.update((va as u32).to_le_bytes());
        hash.update((size as u32).to_le_bytes());
        hash.update(&data);
    }
    Some(hex(&hash.finalize()))
}

pub fn is_supported(xbe: &[u8]) -> Result<(), String> {
    match code_sha256(xbe) {
        Some(digest) if digest == CODE_SHA256 => Ok(()),
        Some(digest) => Err(format!("Unsupported game code SHA-256: {digest}")),
        None => Err("default.xbe is damaged.".into()),
    }
}

pub fn check(iso: &Path, emit: &dyn Fn(&str)) -> Result<Image, String> {
    emit("Checking game-code SHA-256 and image SHA-1. This can take a while...\n");
    let mut f = File::open(iso).map_err(|e| format!("{}: {e}", iso.display()))?;
    is_supported(&default_xbe(&mut f)?)?;
    emit(&format!("default.xbe code matches ({CODE_SHA256})\n"));
    f.rewind().map_err(|e| e.to_string())?;
    let mut hash = Sha1::new();
    let mut chunk = vec![0; 1 << 24];
    loop {
        match f.read(&mut chunk).map_err(|e| format!("{}: {e}", iso.display()))? {
            0 => break,
            n => hash.update(&chunk[..n]),
        }
    }
    let sha1 = hex(&hash.finalize());
    let tested = TESTED_IMAGES.iter().find(|(known, _)| *known == sha1).map(|(_, name)| *name);
    let note = tested.unwrap_or("not a dump this project was tested with, but its code matches");
    emit(&format!("image sha1 {sha1}: {note}\n"));
    Ok(Image { sha1, tested })
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::Cursor;

    fn put(data: &mut [u8], at: usize, value: u32) {
        data[at..at + 4].copy_from_slice(&value.to_le_bytes());
    }

    /// One section at the media-check address, whose branch byte is `branch`.
    fn xbe(branch: u8) -> Vec<u8> {
        let mut x = vec![0; 0x400];
        put(&mut x, 0x104, 0x10000);
        put(&mut x, 0x11C, 1);
        put(&mut x, 0x120, 0x10200);
        put(&mut x, 0x204, MEDIA_PATCH_VA as u32 - 4);
        put(&mut x, 0x20C, 0x300);
        put(&mut x, 0x210, 16);
        x[0x304] = branch;
        x
    }

    #[test]
    fn hash_ignores_the_media_patch_only() {
        assert_eq!(code_sha256(&xbe(0x7D)), code_sha256(&xbe(0xEB)));
        assert_ne!(code_sha256(&xbe(0x7D)), code_sha256(&xbe(0x90)));
        // From scripts/extract_disc.py for the same bytes.
        assert_eq!(code_sha256(&xbe(0x7D)).unwrap(), "95b45ee089cfe62c6ac8d140d14c3bde03b277f74bb6fe737dd998df04f5a515");
    }

    #[test]
    fn malformed_executables_are_errors_not_panics() {
        assert_eq!(code_sha256(b"XBEH"), None);
        let mut x = xbe(0x7D);
        put(&mut x, 0x210, u32::MAX);
        assert_eq!(code_sha256(&x), None);
        assert!(is_supported(&xbe(0x7D)).unwrap_err().contains("Unsupported"));
    }

    #[test]
    fn finds_default_xbe_in_any_known_layout() {
        for base in [0, 0x30600] {
            let mut image = vec![0; base + 40 * SECTOR as usize];
            let descriptor = base + 32 * SECTOR as usize;
            image[descriptor..descriptor + MAGIC.len()].copy_from_slice(MAGIC);
            put(&mut image, descriptor + 0x14, 33);
            put(&mut image, descriptor + 0x18, SECTOR as u32);
            let directory = base + 33 * SECTOR as usize;
            image[directory..directory + SECTOR as usize].fill(0xFF);
            let mut at = directory;
            for (name, sector) in [("a.bin", 35), ("Default.xbe", 34)] {
                put(&mut image, at, 0);
                put(&mut image, at + 4, sector);
                put(&mut image, at + 8, 3);
                image[at + 12] = 0;
                image[at + 13] = name.len() as u8;
                image[at + 14..at + 14 + name.len()].copy_from_slice(name.as_bytes());
                at = (at + 14 + name.len() + 3) & !3;
            }
            let file = base + 34 * SECTOR as usize;
            image[file..file + 3].copy_from_slice(b"xbe");
            assert_eq!(default_xbe(&mut Cursor::new(&image)).unwrap(), b"xbe");
            image.truncate(file + 1);
            assert!(default_xbe(&mut Cursor::new(&image)).unwrap_err().contains("truncated"));
        }
        assert!(default_xbe(&mut Cursor::new(vec![0; 1 << 17])).is_err());
    }

    #[test]
    fn constants_match_the_extractor() {
        let python = include_str!("../../scripts/extract_disc.py");
        assert!(python.contains(CODE_SHA256));
        assert!(TESTED_IMAGES.iter().all(|(sha1, _)| python.contains(sha1)));
    }
}
