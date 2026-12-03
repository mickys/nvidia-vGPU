use super::{
    GenError,
    vulkan_registry::{Registry, children, requirements, resolve_alias, vulkan_api},
};
use std::collections::{BTreeMap, BTreeSet};
use std::fmt::Write;

fn quote(name: &str) -> Result<String, GenError> {
    if name
        .bytes()
        .all(|b| (b' '..=b'~').contains(&b) && !matches!(b, b'"' | b'\\'))
    {
        Ok(format!("\"{name}\""))
    } else {
        Err(GenError::input(format!("invalid catalogue name: {name}")))
    }
}

fn strings(names: BTreeSet<&str>) -> Result<String, GenError> {
    let entries = names.into_iter().map(quote).collect::<Result<Vec<_>, _>>()?;
    Ok(format!("{{{}}}", entries.join(", ")))
}

pub(super) fn generate(registry: &Registry<'_>, catalog: &str) -> Result<Vec<u8>, GenError> {
    let catalog: serde_json::Value = serde_json::from_str(catalog).map_err(GenError::input)?;
    let rows = catalog
        .get("Vulkan")
        .ok_or_else(|| GenError::input("'Vulkan'"))?
        .get("rows")
        .ok_or_else(|| GenError::input("'rows'"))?
        .as_array()
        .ok_or_else(|| GenError::input("expected catalogue rows"))?;
    let mut unassessed = Vec::new();
    for row in rows {
        let row = row
            .as_array()
            .ok_or_else(|| GenError::input("expected catalogue row"))?;
        if row.len() < 3 {
            return Err(GenError::input("list index out of range"));
        }
        if row[2] == "Unassessed" {
            let name = row[0]
                .as_str()
                .ok_or_else(|| GenError::input("expected catalogue row name"))?;
            let description = row[1]
                .as_str()
                .ok_or_else(|| GenError::input("expected catalogue row description"))?;
            unassessed.push((name, description));
        }
    }
    unassessed.sort_by_key(|row| row.0);
    let types: BTreeMap<_, _> = children(registry.root, "types")
        .flat_map(|node| children(node, "type"))
        .filter(|node| vulkan_api(node.attribute("api")))
        .filter_map(|node| Some((node.attribute("name")?, node)))
        .collect();
    let aliases = types
        .iter()
        .filter_map(|(&name, node)| Some((name, node.attribute("alias")?)))
        .collect();
    let mut providers: BTreeMap<_, BTreeSet<_>> = BTreeMap::new();
    for (&extension, &node) in &registry.extensions {
        for item in requirements(node, "type") {
            if let Some(name) = item.attribute("name") {
                providers
                    .entry(resolve_alias(&aliases, name)?)
                    .or_default()
                    .insert(extension);
            }
        }
    }
    let mut core = BTreeSet::new();
    for feature in children(registry.root, "feature")
        .filter(|n| vulkan_api(n.attribute("api")) && n.attribute("number") == Some("1.0"))
    {
        for item in requirements(feature, "type") {
            if let Some(name) = item.attribute("name") {
                core.insert(resolve_alias(&aliases, name)?);
            }
        }
    }
    let mut commands: BTreeMap<_, BTreeSet<_>> = BTreeMap::new();
    for (&name, extensions) in &registry.providers {
        for &extension in extensions {
            commands.entry(extension).or_default().insert(name);
        }
    }
    let mut output = String::from(
        "// Generated from the catalog and vk.xml.\nstatic const CatalogExtension catalog_extensions[] = {\n",
    );
    for &(name, _) in unassessed.iter().filter(|(name, _)| name.starts_with("VK_")) {
        let quoted = quote(name)?;
        let Some(extension) = registry.extensions.get_key_value(name) else {
            let kind = if unassessed.iter().any(|&(n, d)| n == name && d.contains(" · Extension")) {
                "metadata-missing"
            } else {
                "not-extension"
            };
            writeln!(output, "    {{{quoted}, \"{kind}\", {{}}, {{}}}},").expect("formatting into String cannot fail");
            continue;
        };
        let (&key, node) = extension;
        let mut choices = BTreeSet::new();
        for (minor, deps) in registry.closure(key)? {
            if minor > 0 {
                continue;
            }
            let (instance, device) = deps
                .into_iter()
                .filter(|dep| *dep != key)
                .partition(|dep| registry.extensions[dep].attribute("type") == Some("instance"));
            choices.insert(format!("{{{}, {}}}", strings(instance)?, strings(device)?));
        }
        let kind = match node.attribute("type") {
            Some(kind @ ("instance" | "device")) => kind,
            kind => {
                let value = kind.map_or_else(|| "None".to_owned(), |s| format!("'{s}'"));
                return Err(GenError::input(format!("('{name}', {value})")));
            }
        };
        let choices = choices.into_iter().collect::<Vec<_>>().join(", ");
        writeln!(
            output,
            "    {{{quoted}, \"{kind}\", {}, {{{choices}}}}},",
            strings(commands.get(name).cloned().unwrap_or_default())?
        )
        .expect("formatting into String cannot fail");
    }
    output.push_str("};\n\nstatic const CatalogField catalog_fields[] = {\n");
    for (name, _) in unassessed.into_iter().filter(|(name, _)| name.starts_with("Vk")) {
        let Some((structure, field)) = name.split_once('.') else {
            continue;
        };
        let target = resolve_alias(&aliases, structure)?;
        let mut kind = "metadata-missing";
        if let Some(&node) = types.get(target) {
            kind = "other-query";
            if children(node, "member").any(|member| children(member, "name").any(|n| n.text() == Some(field))) {
                let extends = node.attribute("structextends").unwrap_or_default();
                if extends.split(',').any(|name| name == "VkPhysicalDeviceFeatures2") {
                    kind = "features2";
                }
                if extends.split(',').any(|name| name == "VkPhysicalDeviceProperties2") {
                    kind = "properties2";
                }
            }
        }
        writeln!(
            output,
            "    {{{}, \"{kind}\", {}, {}}},",
            quote(name)?,
            strings(providers.get(target).cloned().unwrap_or_default())?,
            core.contains(target)
        )
        .expect("formatting into String cannot fail");
    }
    output.push_str("};\n");
    Ok(output.into_bytes())
}
