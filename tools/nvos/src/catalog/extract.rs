use super::{Catalog, add, guide, invalid, parse, words};
use regex::Regex;
use std::collections::{BTreeMap, BTreeSet, HashMap};
use std::path::{Path, PathBuf};
use std::sync::LazyLock;
use std::{fs, io};

fn regex(pattern: &str) -> Regex {
    Regex::new(pattern).expect("static legacy extraction pattern")
}

fn files(directory: &Path) -> io::Result<Vec<PathBuf>> {
    let mut paths = fs::read_dir(directory)?
        .map(|entry| entry.map(|entry| entry.path()))
        .collect::<io::Result<Vec<_>>>()?;
    paths.sort_unstable();
    Ok(paths)
}

fn filename(path: &Path) -> &str {
    path.file_name().and_then(|name| name.to_str()).unwrap_or_default()
}

fn lossy_text(path: &Path) -> io::Result<String> {
    Ok(String::from_utf8_lossy(&fs::read(path)?).into_owned())
}

fn sdk_patterns() -> &'static BTreeMap<String, Vec<Regex>> {
    static PATTERNS: LazyLock<BTreeMap<String, Vec<Regex>>> = LazyLock::new(|| {
        let families: BTreeMap<String, String> =
            parse(include_bytes!("sdk-families.json")).expect("embedded SDK families");
        families
            .into_iter()
            .map(|(family, patterns)| {
                let patterns = patterns
                    .split_whitespace()
                    .map(|glob| {
                        let pattern = regex::escape(glob).replace(r"\*", ".*").replace(r"\[1\-4\]", "[1-4]");
                        regex(&format!("^{pattern}$"))
                    })
                    .collect();
                (family, patterns)
            })
            .collect()
    });
    &PATTERNS
}

pub(super) fn sdk_files(root: &Path) -> io::Result<Vec<PathBuf>> {
    let mut headers = Vec::new();
    for dir in files(root)? {
        if dir.is_dir() {
            headers.extend(
                files(&dir)?
                    .into_iter()
                    .filter(|path| sdk_patterns().values().flatten().any(|re| re.is_match(filename(path)))),
            );
        }
    }
    Ok(headers)
}

pub(super) fn sdk(catalog: &mut Catalog, root: &Path) -> io::Result<()> {
    let headers = sdk_files(root)?;
    let interfaces = regex(
        r"(?s)(?:\b(I[A-Za-z0-9_]+)\s*:\s*(?:public\s+)?I\w+|DECLARE_INTERFACE(?:_IID)?_?\(\s*(I\w+)[^)]*\))\s*\{([^{}]*)\}",
    );
    let methods = regex(r"(?:STDMETHOD(?:_\(\s*[^,]+,\s*|\(\s*)(\w+)\s*\)|STDMETHODCALLTYPE\s+(\w+))\s*\(");
    let groups = regex(r"\bstruct\s+(\w*(?:FEATURE_DATA\w*|CAPS\d*))\s*\{([^{}]+)\}");
    let fields = regex(r"\b(\w+)\s*(?:\[[^\]]*\])?\s*;");
    let comments = regex(r"(?s)//[^\n]*|/\*.*?\*/");
    let values = regex(
        r"\b(?:D3D\d+_(?:FEATURE|FORMAT_SUPPORT|FORMAT_SUPPORT2|RESOURCE_BINDING_TIER|RAYTRACING_TIER|MESH_SHADER_TIER|VARIABLE_SHADING_RATE_TIER|TILED_RESOURCES_TIER)|D3D_FEATURE_LEVEL|DXGI_FORMAT|DML_OPERATOR|D3D(?:PTEXTURECAPS|PMISCCAPS|DEVCAPS|RASTERCAPS|PRASTERCAPS|PSHADECAPS|PTFILTERCAPS|TEXOPCAPS)|DXVA_Mode|DXVA2_Mode)[A-Za-z0-9_]+\b",
    );
    let wddm = regex(r"(\bD3DKMT[A-Z][a-z]\w*\s*)\(");
    for (family, patterns) in sdk_patterns() {
        for pattern in patterns {
            for path in headers.iter().filter(|path| pattern.is_match(filename(path))) {
                let text = lossy_text(path)?;
                let stem = path.file_stem().and_then(|name| name.to_str()).unwrap_or_default();
                let source = format!(
                    "https://learn.microsoft.com/en-us/windows/win32/api/{}/",
                    stem.to_lowercase()
                );
                let mut sdkrow = |api: &str, name: &str, desc: &str| {
                    let scope = if guide(api).is_some() {
                        "API family listed"
                    } else {
                        "Profile query required"
                    };
                    add(
                        catalog,
                        api,
                        [
                            name,
                            desc,
                            "Unassessed",
                            scope,
                            "Windows SDK 26100",
                            filename(path),
                            &source,
                        ],
                    );
                };
                for interface in interfaces.captures_iter(&text) {
                    let owner = interface
                        .get(1)
                        .or_else(|| interface.get(2))
                        .expect("interface name")
                        .as_str();
                    let api = if family == "Direct3D 11" && owner.contains("Video") {
                        "D3D11 Video"
                    } else {
                        family
                    };
                    for method in methods.captures_iter(&interface[3]) {
                        let name = method.get(1).or_else(|| method.get(2)).expect("method name").as_str();
                        if !matches!(name, "QueryInterface" | "AddRef" | "Release") {
                            sdkrow(
                                api,
                                &format!("{owner}::{name}"),
                                &format!("{} on {owner}.", words(name)),
                            );
                        }
                    }
                }
                for group in groups.captures_iter(&text) {
                    let name = &group[1];
                    let body = comments.replace_all(&group[2], "");
                    for field in fields.captures_iter(&body) {
                        let field = &field[1];
                        sdkrow(
                            family,
                            &format!("{name}.{field}"),
                            &format!("{} · capability reported by {name}.", words(field)),
                        );
                    }
                }
                for name in values.find_iter(&text).map(|m| m.as_str()).collect::<BTreeSet<_>>() {
                    if !name.contains("FORCE_") && !name.contains("FEATURE_DATA") {
                        sdkrow(
                            family,
                            name,
                            &format!("{} · SDK capability, format or value.", words(name)),
                        );
                    }
                }
                if family == "WDDM" {
                    for name in wddm
                        .captures_iter(&text)
                        .map(|m| m.get(1).expect("WDDM name").as_str())
                        .collect::<BTreeSet<_>>()
                    {
                        sdkrow(
                            family,
                            name,
                            &format!("{} · graphics kernel interface.", words(&name[6..])),
                        );
                    }
                }
            }
        }
    }
    Ok(())
}

pub(super) const NVDEC: &str = r"\b(?:cudaVideoCodec_\w+|cudaVideoSurfaceFormat_\w+|cuvid[A-Z]\w+)\b";

pub(super) fn headers_and_idl(catalog: &mut Catalog, inputs: &Path) -> io::Result<()> {
    for (api, file, pattern, url) in [
        (
            "NVENC",
            "nvenc.h",
            r"\b(?:NV_ENC_CAPS_\w+|NV_ENC_CODEC_\w+_GUID|NV_ENC_(?:H264|HEVC|AV1)_PROFILE_\w+_GUID|NvEnc[A-Z]\w+)\b",
            "https://developer.nvidia.com/video-codec-sdk",
        ),
        (
            "NVDEC",
            "nvdec.h",
            NVDEC,
            "https://developer.nvidia.com/video-codec-sdk",
        ),
        (
            "NVAPI",
            "nvapi.h",
            r"(\bNvAPI_[A-Za-z0-9_]+)\s*\(",
            "https://docs.nvidia.com/gameworks/content/gameworkslibrary/coresdk/nvapi/",
        ),
    ] {
        let text = lossy_text(&inputs.join(file))?;
        let pattern = regex(pattern);
        let tokens: BTreeSet<_> = pattern
            .captures_iter(&text)
            .map(|m| m.get(1).or_else(|| m.get(0)).expect("header token").as_str())
            .collect();
        for name in tokens {
            add(
                catalog,
                api,
                [
                    name,
                    &format!("{} · {api} SDK declaration.", words(name)),
                    "Unassessed",
                    "Profile query required",
                    "Vendor runtime",
                    &format!("{api} SDK"),
                    url,
                ],
            );
        }
    }
    let comments = regex(r"//[^\n]*");
    let interface = regex(r"interface\s+(?:mixin\s+)?(\w+)[^{;]*\{([^}]*)\}");
    let methods = regex(r"\b(\w+)\s*\([^;{}]*?\)\s*;");
    let enums = regex(r"enum\s+(GPUFeatureName|GPUTextureFormat)\s*\{([^}]+)");
    let variants = regex(r#""([^"]+)""#);
    for (api, file, url) in [
        ("WebGPU", "webgpu.idl", "https://gpuweb.github.io/gpuweb/"),
        (
            "WebGL",
            "webgl.idl",
            "https://registry.khronos.org/webgl/specs/latest/1.0/",
        ),
        (
            "WebGL 2",
            "webgl2.idl",
            "https://registry.khronos.org/webgl/specs/latest/2.0/",
        ),
    ] {
        let content = fs::read_to_string(inputs.join(file))?;
        let text = comments.replace_all(&content, "");
        let mut row = |name: &str, description: &str| {
            add(
                catalog,
                api,
                [
                    name,
                    description,
                    "Unassessed",
                    "Runtime dependent",
                    "Browser runtime",
                    "Specification",
                    url,
                ],
            );
        };
        for definition in interface.captures_iter(&text) {
            let group = &definition[1];
            for method in methods.captures_iter(&definition[2]) {
                let name = &method[1];
                row(&format!("{group}.{name}"), &format!("{} · {group}", words(name)));
            }
        }
        for definition in enums.captures_iter(&text) {
            for variant in variants.captures_iter(&definition[2]) {
                let name = &variant[1];
                row(name, &format!("{} · {}", words(name), &definition[1]));
            }
        }
    }
    Ok(())
}

fn cuda_pages(inputs: &Path, prefix: &str) -> io::Result<Vec<PathBuf>> {
    Ok(files(inputs)?
        .into_iter()
        .filter(|path| {
            let name = filename(path);
            name.starts_with(prefix) && name.ends_with(".html")
        })
        .collect())
}

pub(super) fn cuda_driver(catalog: &mut Catalog, inputs: &Path) -> io::Result<()> {
    let methods = regex(r#"(?s)class="member_name">\s*<a href="(#[^"]+)"[^>]*>(cu[A-Z]\w*)</a>(.*?)</dd>"#);
    let summary = regex(r#"(?s)class="shortdesc"[^>]*>(.*?)</"#);
    for path in cuda_pages(inputs, "group__CUDA")? {
        let url = format!(
            "https://docs.nvidia.com/cuda/archive/13.0.0/cuda-driver-api/{}",
            filename(&path)
        );
        for method in methods.captures_iter(&fs::read_to_string(path)?) {
            let name = &method[2];
            let desc = summary.captures(&method[3]).map_or_else(
                || format!("{} · CUDA driver operation.", words(&name[2..])),
                |brief| clean(&brief[1]),
            );
            add(
                catalog,
                "CUDA",
                [
                    name,
                    &desc,
                    "Unassessed",
                    "CUDA 13.0 family",
                    "Vendor runtime",
                    "CUDA 13.0",
                    &format!("{url}{}", &method[1]),
                ],
            );
        }
    }
    Ok(())
}

pub(super) fn cuda_remaining(catalog: &mut Catalog, inputs: &Path) -> io::Result<()> {
    let types = fs::read_to_string(inputs.join("group__CUDA__TYPES.html"))?;
    let attributes = regex(r#"(?s)class="enum-member-name-def">(CU_DEVICE_ATTRIBUTE_\w+).*?</dt>\s*<dd>(.*?)</dd>"#);
    for attribute in attributes.captures_iter(&types) {
        add(
            catalog,
            "CUDA",
            [
                &attribute[1],
                &clean(&attribute[2]),
                "Unassessed",
                "Profile query required",
                "Vendor runtime",
                "CUDA 13.0",
                "https://docs.nvidia.com/cuda/archive/13.0.0/cuda-driver-api/group__CUDA__TYPES.html",
            ],
        );
    }
    let methods = regex(r#"(?s)class="member_name">\s*<a href="(#[^"]+)"[^>]*>(cuda[A-Z]\w*)</a>(.*?)</dd>"#);
    for path in cuda_pages(inputs, "group__CUDART")? {
        let url = format!(
            "https://docs.nvidia.com/cuda/archive/13.0.0/cuda-runtime-api/{}",
            filename(&path)
        );
        for method in methods.captures_iter(&fs::read_to_string(path)?) {
            let name = &method[2];
            add(
                catalog,
                "CUDA Runtime",
                [
                    name,
                    &format!("{} · CUDA runtime operation.", words(&name[4..])),
                    "Unassessed",
                    "CUDA 13.0 family",
                    "Vendor runtime",
                    "CUDA 13.0",
                    &format!("{url}{}", &method[1]),
                ],
            );
        }
    }
    Ok(())
}

fn clean(text: &str) -> String {
    static TAGS: LazyLock<Regex> = LazyLock::new(|| regex("<[^>]*>"));
    static REFERENCE: LazyLock<Regex> =
        LazyLock::new(|| regex(r"&(#(?:[0-9]+|[xX][0-9a-fA-F]+);?|[^\t\n\x0c <&#;]{1,32};?)"));
    // HTML5 names from the Python standard library's html.entities table.
    static NAMED: LazyLock<HashMap<String, String>> =
        LazyLock::new(|| parse(include_bytes!("html-entities.json")).expect("embedded HTML entities"));
    let stripped = TAGS.replace_all(text, " ");
    let unescaped = REFERENCE.replace_all(&stripped, |captures: &regex::Captures<'_>| {
        let reference = &captures[1];
        if let Some(numeric) = reference.strip_prefix('#') {
            return decode_numeric(numeric);
        }
        for (index, _) in reference
            .char_indices()
            .chain(std::iter::once((reference.len(), ' ')))
            .rev()
        {
            if let Some(value) = NAMED.get(&reference[..index]) {
                return format!("{value}{}", &reference[index..]);
            }
        }
        captures[0].to_owned()
    });
    unescaped
        .split(|c: char| c.is_whitespace() || matches!(c, '\u{1c}'..='\u{1f}'))
        .filter(|word| !word.is_empty())
        .collect::<Vec<_>>()
        .join(" ")
}

fn decode_numeric(reference: &str) -> String {
    let digits = reference.trim_end_matches(';');
    let number = if let Some(hex) = digits.strip_prefix(['x', 'X']) {
        u32::from_str_radix(hex, 16)
    } else {
        digits.parse()
    }
    .unwrap_or(u32::MAX);
    const WINDOWS_1252: [char; 32] = [
        '€', '\u{81}', '‚', 'ƒ', '„', '…', '†', '‡', 'ˆ', '‰', 'Š', '‹', 'Œ', '\u{8d}', 'Ž', '\u{8f}', '\u{90}', '‘',
        '’', '“', '”', '•', '–', '—', '˜', '™', 'š', '›', 'œ', '\u{9d}', 'ž', 'Ÿ',
    ];
    match number {
        0 => "�".into(),
        0x80..=0x9f => WINDOWS_1252[(number - 0x80) as usize].to_string(),
        1..=8 | 0xb | 0xe..=0x1f | 0x7f | 0xfdd0..=0xfdef => String::new(),
        n if n <= 0x10ffff && n & 0xffff >= 0xfffe => String::new(),
        n => char::from_u32(n).unwrap_or('�').to_string(),
    }
}

pub(super) fn require_regular(path: &Path) -> io::Result<()> {
    if path.symlink_metadata()?.file_type().is_file() {
        Ok(())
    } else {
        Err(invalid(format!("Expected regular file: {}", path.display())))
    }
}
