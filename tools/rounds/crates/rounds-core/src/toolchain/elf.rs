use super::invalid;
use std::fs::File;
use std::io::{self, Read, Seek, SeekFrom};
use std::path::{Path, PathBuf};

const SEARCH: &[&str] = &[
    "/usr/local/lib/x86_64-linux-gnu",
    "/usr/local/lib",
    "/usr/lib/x86_64-linux-gnu",
    "/usr/lib",
];

#[derive(Default)]
pub(super) struct Dependencies {
    pub interpreter: Option<PathBuf>,
    pub names: Vec<String>,
    search_path: String,
}

impl Dependencies {
    pub fn resolve(&self, needed_by: &Path, name: &str) -> io::Result<PathBuf> {
        let origin = needed_by.parent().expect("ELF input has a parent");
        let expand = |entry: &str| {
            PathBuf::from(
                entry
                    .replace("${ORIGIN}", &origin.to_string_lossy())
                    .replace("$ORIGIN", &origin.to_string_lossy()),
            )
        };
        let found = if name.contains('/') {
            let path = expand(name);
            (path.is_absolute() && path.is_file()).then_some(path)
        } else {
            self.search_path
                .split(':')
                .filter(|entry| !entry.is_empty())
                .map(expand)
                .filter(|path| path.is_absolute())
                .chain(SEARCH.iter().map(PathBuf::from))
                .chain(std::iter::once(origin.to_owned()))
                .map(|dir| dir.join(name))
                .find(|path| path.is_file())
        };
        found.ok_or_else(|| invalid(format!("unresolved ELF dependency {name} in {}", needed_by.display())))
    }
}

#[derive(Clone, Copy)]
struct Segment {
    kind: u32,
    offset: u64,
    address: u64,
    bytes: u64,
}

fn number(bytes: &[u8], offset: usize, width: usize) -> u64 {
    let mut little_endian = [0; 8];
    little_endian[..width].copy_from_slice(&bytes[offset..offset + width]);
    u64::from_le_bytes(little_endian)
}

fn read_at(file: &mut File, offset: u64, length: u64) -> io::Result<Vec<u8>> {
    // Program headers, dynamic entries and dynamic string tables only.
    const MAX_TABLE: u64 = 16 * 1024 * 1024;
    let file_length = file.metadata()?.len();
    if length > MAX_TABLE || offset.checked_add(length).is_none_or(|end| end > file_length) {
        return Err(invalid("invalid ELF table range"));
    }
    file.seek(SeekFrom::Start(offset))?;
    let mut bytes = vec![0; length as usize];
    file.read_exact(&mut bytes)?;
    Ok(bytes)
}

fn string_at(table: &[u8], index: u64) -> io::Result<&str> {
    let start = usize::try_from(index).map_err(|_| invalid("ELF string offset out of range"))?;
    let end = table
        .get(start..)
        .and_then(|bytes| bytes.iter().position(|byte| *byte == 0))
        .ok_or_else(|| invalid("unterminated ELF string"))?;
    std::str::from_utf8(&table[start..start + end]).map_err(io::Error::other)
}

pub(super) fn read(path: &Path) -> io::Result<Dependencies> {
    let mut file = File::open(path)?;
    let mut magic = [0; 4];
    match file.read_exact(&mut magic) {
        Ok(()) if magic == *b"\x7fELF" => (),
        Ok(()) => return Ok(Dependencies::default()),
        Err(error) if error.kind() == io::ErrorKind::UnexpectedEof => return Ok(Dependencies::default()),
        Err(error) => return Err(error),
    }
    parse(&mut file).map_err(|error| io::Error::new(error.kind(), format!("{}: {error}", path.display())))
}

fn parse(file: &mut File) -> io::Result<Dependencies> {
    let identity = read_at(file, 0, 16)?;
    if identity[4] == 1 {
        // Clang's resource tree includes i386 target runtimes. They are
        // hashed build data; the ELF64 host cannot load them.
        return Ok(Dependencies::default());
    }
    let header = read_at(file, 0, 64)?;
    if header[4..7] != [2, 1, 1] {
        return Err(invalid("expected ELF64 little-endian executable or object"));
    }
    let entry_size = number(&header, 54, 2);
    let count = number(&header, 56, 2);
    if count == 0 {
        return Ok(Dependencies::default());
    }
    if entry_size != 56 {
        return Err(invalid("unexpected ELF64 program header size"));
    }
    let headers = read_at(file, number(&header, 32, 8), entry_size * count)?;
    let segments: Vec<_> = headers
        .as_chunks::<56>()
        .0
        .iter()
        .map(|entry| Segment {
            kind: number(entry, 0, 4) as u32,
            offset: number(entry, 8, 8),
            address: number(entry, 16, 8),
            bytes: number(entry, 32, 8),
        })
        .collect();
    let mut result = Dependencies::default();
    if let Some(interpreter) = segments.iter().find(|segment| segment.kind == 3) {
        let bytes = read_at(file, interpreter.offset, interpreter.bytes)?;
        result.interpreter = Some(PathBuf::from(string_at(&bytes, 0)?));
    }
    let Some(dynamic) = segments.iter().find(|segment| segment.kind == 2) else {
        return Ok(result);
    };
    let mut needed = Vec::new();
    let (mut strings, mut length, mut runpath, mut rpath) = (None, None, None, None);
    let bytes = read_at(file, dynamic.offset, dynamic.bytes)?;
    let (items, remainder) = bytes.as_chunks::<16>();
    if !remainder.is_empty() {
        return Err(invalid("misaligned ELF dynamic table"));
    }
    for item in items {
        let value = number(item, 8, 8);
        match number(item, 0, 8) {
            0 => break,
            1 => needed.push(value),
            5 => strings = Some(value),
            10 => length = Some(value),
            15 => rpath = Some(value),
            29 => runpath = Some(value),
            _ => (),
        }
    }
    if needed.is_empty() {
        return Ok(result);
    }
    let address = strings.ok_or_else(|| invalid("missing ELF dynamic string table"))?;
    let length = length.ok_or_else(|| invalid("missing ELF dynamic string table size"))?;
    let offset = segments
        .iter()
        .filter(|segment| segment.kind == 1)
        .find_map(|segment| {
            let displacement = address.checked_sub(segment.address)?;
            (displacement.checked_add(length)? <= segment.bytes)
                .then(|| segment.offset.checked_add(displacement))
                .flatten()
        })
        .ok_or_else(|| invalid("ELF dynamic string table is not backed by a load segment"))?;
    let table = read_at(file, offset, length)?;
    for index in needed {
        result.names.push(string_at(&table, index)?.to_owned());
    }
    if let Some(index) = runpath.or(rpath) {
        result.search_path = string_at(&table, index)?.to_owned();
    }
    Ok(result)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn reads_dynamic_dependencies_from_a_system_elf() {
        // The build host distro owns dash. Reading the file is sufficient.
        let dependencies = read(Path::new("/usr/bin/dash")).unwrap();
        assert!(dependencies.names.iter().any(|name| name == "libc.so.6"));
        assert!(dependencies.interpreter.unwrap().is_absolute());
    }

    #[test]
    fn unresolved_dependency_names_the_requiring_file() {
        let error = Dependencies::default()
            .resolve(Path::new("/usr/bin/dash"), "rounds-test-absent.so")
            .unwrap_err();
        assert!(error.to_string().contains("rounds-test-absent.so in /usr/bin/dash"));
    }
}
