use super::{Catalog, add, guide, invalid, words};
use regex::Regex;
use roxmltree::{Document, Node};
use std::collections::HashMap;
use std::{fs, io, path::Path};

const XML_OPTIONS: roxmltree::ParsingOptions = roxmltree::ParsingOptions {
    allow_dtd: true,
    nodes_limit: 2_000_000,
};

const REGISTRIES: &[(&str, &str, &str, f64)] = &[
    ("OpenGL", "gl", "gl", 4.6),
    ("OpenGL ES", "gl", "gles2", 3.2),
    ("OpenGL ES", "gl", "gles1", 1.1),
    ("WGL", "wgl", "wgl", 1.0),
    ("Vulkan", "vk", "vulkan", 1.3),
    ("OpenCL", "cl", "opencl", 3.0),
    ("EGL", "egl", "egl", 1.5),
    ("OpenXR", "xr", "openxr", 1.1),
];

fn source(key: &str) -> &'static str {
    match key {
        "gl" | "wgl" => "https://github.com/KhronosGroup/OpenGL-Registry",
        "vk" => "https://github.com/KhronosGroup/Vulkan-Docs",
        "cl" => "https://github.com/KhronosGroup/OpenCL-Docs",
        "egl" => "https://github.com/KhronosGroup/EGL-Registry",
        "xr" => "https://github.com/KhronosGroup/OpenXR-SDK-Source",
        _ => unreachable!("unknown registry"),
    }
}

fn children<'a, 'input>(node: Node<'a, 'input>, tag: &'static str) -> impl Iterator<Item = Node<'a, 'input>> {
    node.children().filter(move |child| child.has_tag_name(tag))
}

fn nested<'a, 'input>(
    node: Node<'a, 'input>,
    parent: &'static str,
    tag: &'static str,
) -> impl Iterator<Item = Node<'a, 'input>> {
    children(node, parent).flat_map(move |node| children(node, tag))
}

fn value<'a>(node: Node<'a, '_>, tag: &'static str) -> Option<&'a str> {
    children(node, tag).next().and_then(|child| child.text())
}

fn features<'a, 'input>(node: Node<'a, 'input>) -> impl Iterator<Item = Node<'a, 'input>> {
    children(node, "feature").chain(nested(node, "extensions", "extension"))
}

fn requirements<'a, 'input, 'tag>(
    node: Node<'a, 'input>,
    tag: &'tag str,
) -> impl Iterator<Item = Node<'a, 'input>> + use<'a, 'input, 'tag> {
    children(node, "require").filter(move |req| {
        req.attribute("api")
            .is_none_or(|apis| apis.is_empty() || apis.split(',').any(|api| api == tag))
    })
}

fn registry_row(catalog: &mut Catalog, api: &str, key: &str, name: &str, description: &str, scope: &str) {
    add(
        catalog,
        api,
        [
            name,
            description,
            "Unassessed",
            scope,
            "Installable runtime",
            "Registry",
            source(key),
        ],
    );
}

pub(super) fn commands(catalog: &mut Catalog, inputs: &Path) -> io::Result<()> {
    let foreign = Regex::new(r"(?i)_(xlib|xcb|wayland|android|metal|macos|ios|fuchsia|directfb|screen_surface|ggp|vi_surface|drm|acquire_xlib|display_surface_counter_android)").expect("static pattern");
    for &(api, key, tag, limit) in REGISTRIES {
        let xml = fs::read_to_string(inputs.join(format!("{key}.xml")))?;
        let document = Document::parse_with_options(&xml, XML_OPTIONS).map_err(invalid)?;
        let root = document.root_element();
        let definitions: HashMap<_, _> = nested(root, "commands", "command")
            .filter_map(|command| {
                let name = children(command, "proto")
                    .next()
                    .and_then(|proto| value(proto, "name"))
                    .or_else(|| command.attribute("name"))?;
                Some((name, command))
            })
            .collect();
        for feature in features(root) {
            let extension = feature.has_tag_name("extension");
            let supported = feature
                .attribute(if extension { "supported" } else { "api" })
                .unwrap_or("");
            if !supported.split(['|', ',']).any(|supported| supported == tag)
                || feature
                    .attribute("platform")
                    .is_some_and(|p| !matches!(p, "" | "win32" | "provisional"))
            {
                continue;
            }
            let name = feature
                .attribute("name")
                .ok_or_else(|| invalid("Registry feature missing name"))?;
            if foreign.is_match(name) {
                continue;
            }
            let number = feature.attribute("number");
            let base = !extension && number.unwrap_or("0").parse::<f64>().map_err(invalid)? <= limit;
            let scope = if base && guide(api).is_some() {
                "Published API version"
            } else {
                "Profile query required"
            };
            let tier = if extension {
                "Extension".to_owned()
            } else {
                format!("Core {}", number.unwrap_or(""))
            };
            registry_row(catalog, api, key, name, &format!("{} · {tier}", words(name)), scope);
            for command in requirements(feature, tag).flat_map(|req| children(req, "command")) {
                let symbol = command
                    .attribute("name")
                    .ok_or_else(|| invalid("Registry command missing name"))?;
                let bare = ["gl", "wgl", "vk", "cl", "egl", "xr"]
                    .into_iter()
                    .find_map(|prefix| {
                        symbol
                            .strip_prefix(prefix)
                            .filter(|suffix| suffix.as_bytes().first().is_some_and(u8::is_ascii_uppercase))
                    })
                    .unwrap_or(symbol);
                let params: Vec<_> = definitions
                    .get(symbol)
                    .into_iter()
                    .flat_map(|command| children(*command, "param"))
                    .map(|param| value(param, "name").unwrap_or(""))
                    .collect();
                let mut description = format!("{} · {name}", words(bare));
                if !params.is_empty() {
                    description.push_str(&format!(" ({})", params.join(", ")));
                }
                registry_row(catalog, api, key, symbol, &description, scope);
            }
        }
        if key == "vk" {
            for node in nested(root, "types", "type") {
                let group = node.attribute("name").unwrap_or("");
                if !group.starts_with("VkPhysicalDevice")
                    || !(group.contains("Features")
                        || group.contains("Properties")
                        || group == "VkPhysicalDeviceLimits")
                {
                    continue;
                }
                for field in children(node, "member").filter_map(|member| value(member, "name")) {
                    if matches!(field, "" | "pNext" | "sType") {
                        continue;
                    }
                    add(
                        catalog,
                        api,
                        [
                            &format!("{group}.{field}"),
                            &format!("{} · device capability query", words(field)),
                            "Unassessed",
                            "Profile query required",
                            "Vulkan ICD",
                            "Vk reference",
                            &format!("https://docs.vulkan.org/refpages/latest/refpages/source/{group}.html"),
                        ],
                    );
                }
            }
        }
    }
    Ok(())
}

pub(super) fn enums_and_formats(catalog: &mut Catalog, inputs: &Path) -> io::Result<()> {
    for (api, key, tag, prefix) in [
        ("OpenGL", "gl", "gl", "GL_"),
        ("OpenGL ES", "gl", "gles2", "GL_"),
        ("OpenCL", "cl", "opencl", "CL_"),
    ] {
        let xml = fs::read_to_string(inputs.join(format!("{key}.xml")))?;
        let document = Document::parse_with_options(&xml, XML_OPTIONS).map_err(invalid)?;
        for feature in features(document.root_element()) {
            let supported = feature
                .attribute("api")
                .or_else(|| feature.attribute("supported"))
                .unwrap_or("");
            if !supported.split(['|', ',']).any(|supported| supported == tag) {
                continue;
            }
            for entry in requirements(feature, tag).flat_map(|req| children(req, "enum")) {
                let name = entry.attribute("name").unwrap_or("");
                let Some(bare) = name.strip_prefix(prefix) else {
                    continue;
                };
                if key == "cl"
                    && !super::starts_with(
                        name,
                        &[
                            "CL_DEVICE_",
                            "CL_PLATFORM_",
                            "CL_MEM_",
                            "CL_QUEUE_",
                            "CL_IMAGE_",
                            "CL_KERNEL_",
                            "CL_COMMAND_",
                        ],
                    )
                {
                    continue;
                }
                if key == "gl"
                    && ![
                        "MAX_",
                        "COMPRESSED_",
                        "INTERNALFORMAT",
                        "TEXTURE_",
                        "_SAMPLES",
                        "_FLOAT",
                        "FRAMEBUFFER_",
                        "SHADER_",
                        "BUFFER_",
                        "DEPTH",
                        "STENCIL",
                        "RGBA",
                        "RGB",
                        "SAMPLER_",
                    ]
                    .iter()
                    .any(|token| name.contains(token))
                {
                    continue;
                }
                registry_row(
                    catalog,
                    api,
                    key,
                    name,
                    &format!(
                        "{} · {}",
                        words(bare).to_lowercase(),
                        feature.attribute("name").unwrap_or("")
                    ),
                    "Profile query required",
                );
            }
        }
    }
    let xml = fs::read_to_string(inputs.join("vk.xml"))?;
    let document = Document::parse_with_options(&xml, XML_OPTIONS).map_err(invalid)?;
    for format in nested(document.root_element(), "formats", "format") {
        let name = format
            .attribute("name")
            .ok_or_else(|| invalid("Vulkan format missing name"))?;
        let description = format!(
            "Image format with {} bytes per block and {} texels per block. Usage support is queried per format.",
            format.attribute("blockSize").unwrap_or("?"),
            format.attribute("texelsPerBlock").unwrap_or("?")
        );
        add(
            catalog,
            "Vulkan",
            [
                name,
                &description,
                "Unassessed",
                "Profile query required",
                "Vulkan ICD",
                "VkFormat",
                "https://docs.vulkan.org/refpages/latest/refpages/source/VkFormat.html",
            ],
        );
    }
    Ok(())
}
