#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Generate a frozen per-row sweep from a catalog and the Vulkan registry."""

import argparse
from collections import defaultdict
import json
from pathlib import Path
import xml.etree.ElementTree as ET

from gen_vulkan_unsupported import Registry, vulkan_api


def applicable(require):
    return vulkan_api(require.get("api"))


def cpp_strings(names):
    return "{" + ", ".join(json.dumps(name) for name in sorted(names)) + "}"


def generate(catalog, xml, supplement, out):
    registry = Registry(xml, supplement)
    root = ET.parse(xml).getroot()
    rows = [row for row in json.loads(catalog.read_text())["Vulkan"]["rows"]
            if row[2] == "Unassessed"]
    types = {node.get("name"): node for node in root.findall("types/type")
             if node.get("name") and vulkan_api(node.get("api"))}
    providers = defaultdict(set)
    core = defaultdict(set)
    roots = {}

    def canonical(name):
        while name in types and types[name].get("alias"):
            name = types[name].get("alias")
        return name

    for name, extension in registry.extensions.items():
        for require in extension.findall("require"):
            if applicable(require):
                for node in require.findall("type"):
                    providers[canonical(node.get("name"))].add(name)
    for feature in root.findall("feature"):
        if vulkan_api(feature.get("api")):
            for require in feature.findall("require"):
                if applicable(require):
                    for node in require.findall("type"):
                        core[canonical(node.get("name"))].add(feature.get("number"))
    for name, node in types.items():
        roots[name] = set(node.get("structextends", "").split(","))

    target_names = sorted(row[0] for row in rows if row[0].startswith("VK_"))
    commands_by_extension = defaultdict(set)
    for command, extensions in registry.providers.items():
        for name in extensions:
            commands_by_extension[name].add(command)
    out.write("// Generated from the catalog and vk.xml.\n")
    out.write("static const CatalogExtension catalog_extensions[] = {\n")
    for name in target_names:
        extension = registry.extensions.get(name)
        if extension is None:
            kind = "metadata-missing" if any(r[0] == name and " · Extension" in r[1]
                                             for r in rows) else "not-extension"
            out.write(f'    {{"{name}", "{kind}", {{}}, {{}}}},\n')
            continue
        choices = []
        for minor, dependencies in registry.closure(name):
            if minor:
                continue
            instance = []
            device = []
            for dep in dependencies - {name}:
                kind = registry.extensions[dep].get("type")
                (instance if kind == "instance" else device).append(dep)
            choices.append("{" + cpp_strings(instance) + ", " + cpp_strings(device) + "}")
        kind = extension.get("type")
        if kind not in ("device", "instance"):
            raise ValueError((name, kind))
        out.write(f'    {{"{name}", "{kind}", {cpp_strings(commands_by_extension[name])}, '
                  f'{{{", ".join(sorted(set(choices)))}}}}},\n')
    out.write("};\n\nstatic const CatalogField catalog_fields[] = {\n")
    for name in sorted(row[0] for row in rows if row[0].startswith("Vk") and "." in row[0]):
        struct, field = name.split(".", 1)
        target = canonical(struct)
        node = types.get(target)
        members = {m.findtext("name"): m for m in node.findall("member")} if node is not None else {}
        kind = "metadata-missing" if field not in members and node is None else "other-query"
        if "VkPhysicalDeviceFeatures2" in roots.get(target, ()) and field in members:
            kind = "features2"
        if "VkPhysicalDeviceProperties2" in roots.get(target, ()) and field in members:
            kind = "properties2"
        out.write(f'    {{"{name}", "{kind}", {cpp_strings(providers[target])}, '
                  f'{"true" if "1.0" in core[target] else "false"}}},\n')
    out.write("};\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("catalog", type=Path)
    parser.add_argument("registry", type=Path)
    parser.add_argument("supplement", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    with args.output.open("w", encoding="utf-8") as output:
        generate(args.catalog, args.registry, args.supplement, output)


if __name__ == "__main__":
    main()
