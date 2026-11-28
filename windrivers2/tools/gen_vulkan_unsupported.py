#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Generate tests/vulkan_unsupported_table.inc from the Khronos registry.

For each command named in tests/vulkan_unsupported_commands.txt the table
records, from vk.xml:
  * its level (physical-device or device command, by the first parameter),
  * the lowest core version that provides it, if any, and every extension that
    provides it,
  * for a provider that has the command only together with something else
    (<require depends="...">), the extensions named by that condition: the
    provider alone does not make the command available,
and, for each of those extensions and everything they depend on, whether it is
an instance or a device extension, one complete set of extension dependencies,
and the core version that set still needs (0 if none).

If vulkan_registry_supplement.xml is beside <commands.txt>, its commands and
extensions are added where <vk.xml> does not have them.

  gen_vulkan_unsupported.py <vk.xml> <commands.txt> <table.inc>          write
  gen_vulkan_unsupported.py --check <vk.xml> <commands.txt> <table.inc>  compare
"""
import os
import re
import sys
import xml.etree.ElementTree as ET

MAX_PROVIDERS = 3
MAX_DEPENDENCIES = 12
VERSION = re.compile(r"VK(?:_[A-Z]+)?_VERSION_(\d+)_(\d+)$")
TOKEN = re.compile(r"\s*([()+,]|[A-Za-z0-9_]+)")


def fail(message):
    sys.exit("gen_vulkan_unsupported: " + message)


def vulkan_api(value):
    return value is None or "vulkan" in value.split(",")


# Adds the supplement's commands and extensions that the registry lacks, and
# returns how many it added.
def add_missing(root, extra):
    def key(element):
        return element.get("name") or element.findtext("proto/name")

    added = 0
    for section in ("commands", "extensions"):
        target = root.find(section)
        present = {key(element) for element in target}
        for element in extra.find(section):
            if key(element) not in present:
                target.append(element)
                added += 1
    return added


class Registry:
    def __init__(self, path, supplement=None):
        root = ET.parse(path).getroot()
        self.supplemented = 0
        if supplement:
            self.supplemented = add_missing(root, ET.parse(supplement).getroot())
        self.header_version = None
        for define in root.iter("type"):
            if define.get("category") == "define":
                text = "".join(define.itertext())
                match = re.search(r"#define\s+VK_HEADER_VERSION\s+(\d+)", text)
                if match and vulkan_api(define.get("api")):
                    self.header_version = int(match.group(1))
        self.first_parameter = {}
        alias = {}
        for command in root.find("commands"):
            if not vulkan_api(command.get("api")):
                continue
            if command.get("alias"):
                alias[command.get("name")] = command.get("alias")
            else:
                self.first_parameter[command.find("proto/name").text] = \
                    command.find("param/type").text
        for name, target in alias.items():
            while target in alias:
                target = alias[target]
            self.first_parameter[name] = self.first_parameter[target]
        self.core = {}       # command -> lowest core (major, minor)
        self.providers = {}  # command -> [extension], registry order
        # (command, extension) -> None if some <require> without 'depends' has
        # the command, else the extensions the conditions name.
        self.conditions = {}
        for feature in root.findall("feature"):
            if not vulkan_api(feature.get("api")):
                continue
            version = tuple(int(x) for x in feature.get("number").split("."))
            for require in feature.findall("require"):
                if not vulkan_api(require.get("api")):
                    continue
                for command in require.findall("command"):
                    name = command.get("name")
                    self.core[name] = min(version, self.core.get(name, version))
        self.extensions = {}
        for extension in root.find("extensions"):
            if "vulkan" not in (extension.get("supported") or "").split(","):
                continue
            self.extensions[extension.get("name")] = extension
            for require in extension.findall("require"):
                if not vulkan_api(require.get("api")):
                    continue
                for command in require.findall("command"):
                    found = self.providers.setdefault(command.get("name"), [])
                    if extension.get("name") not in found:
                        found.append(extension.get("name"))
                    key = (command.get("name"), extension.get("name"))
                    depends = require.get("depends")
                    if not depends:
                        self.conditions[key] = None
                    elif self.conditions.get(key, set()) is not None:
                        named = {token for token in re.findall(r"VK_[A-Za-z0-9_]+", depends)
                                 if not VERSION.match(token)}
                        self.conditions[key] = self.conditions.get(key, set()) | named

    # A 'depends' expression as a list of alternatives, each (minor, set of
    # extensions). '+' is AND, ',' is OR; they bind equally, left to right.
    def alternatives(self, expression, active):
        tokens = []
        position = 0
        while position < len(expression):
            match = TOKEN.match(expression, position)
            if not match:
                fail("cannot parse depends: " + expression)
            tokens.append(match.group(1))
            position = match.end()

        def term():
            token = tokens.pop(0)
            if token == "(":
                value = chain()
                if tokens.pop(0) != ")":
                    fail("unbalanced depends: " + expression)
                return value
            version = VERSION.match(token)
            if version:
                if version.group(1) != "1":
                    fail("unexpected version " + token)
                return [(int(version.group(2)), frozenset())]
            return self.closure(token, active)

        def chain():
            value = term()
            while tokens and tokens[0] in "+,":
                operator = tokens.pop(0)
                other = term()
                if operator == ",":
                    value = value + other
                else:
                    value = [(max(a, b), x | y) for a, x in value for b, y in other]
                value = prune(value)
            return value

        value = chain()
        if tokens:
            fail("trailing tokens in depends: " + expression)
        return value

    # Alternatives that enable `name` together with all it depends on.
    def closure(self, name, active=()):
        if name not in self.extensions:
            fail("unknown extension " + name)
        if name in active:
            return []
        depends = self.extensions[name].get("depends")
        if not depends:
            return [(0, frozenset([name]))]
        return prune([(minor, found | {name}) for minor, found in
                      self.alternatives(depends, active + (name,))])

    # The alternative needing the lowest core version, then the fewest names.
    def choose(self, name):
        found = self.closure(name)
        if not found:
            fail("no way to satisfy " + name)
        minor, names = min(found, key=lambda a: (a[0], len(a[1]), sorted(a[1])))
        return minor, names - {name}


def prune(alternatives):
    unique = sorted(set(alternatives), key=lambda a: (a[0], len(a[1]), sorted(a[1])))
    kept = []
    for minor, names in unique:
        if not any(m <= minor and n <= names for m, n in kept):
            kept.append((minor, names))
    return kept


def generate(xml_path, list_path):
    supplement = os.path.join(os.path.dirname(list_path),
                              "vulkan_registry_supplement.xml")
    registry = Registry(xml_path, supplement if os.path.exists(supplement) else None)
    with open(list_path) as stream:
        commands = [line.strip() for line in stream
                    if line.strip() and not line.startswith("#")]
    if len(set(commands)) != len(commands):
        fail("duplicate command in the list")

    rows = []
    wanted = set()
    for command in commands:
        if command not in registry.first_parameter:
            fail("command not in the registry: " + command)
        first = registry.first_parameter[command]
        if first == "VkPhysicalDevice":
            physical = True
        elif first in ("VkDevice", "VkQueue", "VkCommandBuffer"):
            physical = False
        else:
            fail("instance or global command is not handled: " + command)
        core = registry.core.get(command)
        providers = registry.providers.get(command, [])
        if core:
            if core[0] != 1 or core[1] == 0:
                fail("a Vulkan 1.0 command cannot be unsupported: " + command)
        elif not providers:
            fail("no provider: " + command)
        if len(providers) > MAX_PROVIDERS:
            fail("too many providers: " + command)
        rows.append((command, physical, core[1] if core else 0, providers))
        wanted.update(providers)

    chosen = {}
    pending = sorted(wanted)
    while pending:
        name = pending.pop()
        if name in chosen:
            continue
        chosen[name] = registry.choose(name)
        pending.extend(chosen[name][1])

    names = sorted(chosen)
    index = {name: i for i, name in enumerate(names)}

    # Dependencies first, so that a request lists them before what needs them.
    def ordered(dependencies):
        done = []

        def visit(name):
            if name in done:
                return
            for other in sorted(chosen[name][1] & dependencies):
                if name not in chosen[other][1]:
                    visit(other)
            done.append(name)

        for name in sorted(dependencies):
            visit(name)
        return done

    out = [
        "// SPDX-License-Identifier: MIT",
        "// Generated by tools/gen_vulkan_unsupported.py from vk.xml (header version %s)."
        % registry.header_version,
    ] + ([
        "// Entries it lacks come from tests/vulkan_registry_supplement.xml."
    ] if registry.supplemented else []) + [
        "// Do not edit. Regenerate with: make vulkan-unsupported-table",
        "",
        "// {name, instance extension, provides a listed command,",
        "//  core 1.x minor its dependencies still need (0: none), dependencies}",
        "static const UnsupportedExtension unsupported_extensions[] = {",
    ]
    for name in names:
        minor, dependencies = chosen[name]
        if len(dependencies) > MAX_DEPENDENCIES:
            fail("too many dependencies: " + name)
        listed = ", ".join(str(index[d]) for d in ordered(dependencies))
        out.append('    /* %2d */ {"%s", %s, %s, %d, %d, {%s}},' % (
            index[name], name,
            "true" if registry.extensions[name].get("type") == "instance" else "false",
            "true" if name in wanted else "false", minor, len(dependencies),
            listed or "0"))
    out += [
        "};",
        "",
        "// {name, physical-device command, core 1.x minor (0: extension only),",
        "//  provider count, providers as indices into unsupported_extensions,",
        "//  for each provider that has the command only under a condition, the",
        "//  extensions that condition names (a core version above 1.0 aside)}",
        "static const UnsupportedCommand unsupported_commands[] = {",
    ]
    for command, physical, minor, providers in rows:
        listed = ", ".join(str(index[p]) for p in providers)
        comment = " ".join(providers) if providers else "Vulkan 1.%d" % minor
        conditions = [registry.conditions.get((command, p)) for p in providers]
        extra = ""
        if any(c is not None for c in conditions):
            extra = ", {%s}" % ", ".join(
                "nullptr" if c is None else '"%s"' % " ".join(sorted(c))
                for c in conditions)
        out.append('    {"%s", %s, %d, %d, {%s}%s}, // %s' % (
            command, "true" if physical else "false", minor, len(providers),
            listed or "0", extra, comment))
    out += ["};", ""]
    return "\n".join(out)


def main(arguments):
    check = arguments[:1] == ["--check"]
    if check:
        arguments = arguments[1:]
    if len(arguments) != 3:
        fail(__doc__)
    text = generate(arguments[0], arguments[1])
    if check:
        with open(arguments[2]) as stream:
            if stream.read() != text:
                fail(arguments[2] + " does not match the registry and command list")
        print("table matches the registry")
    else:
        with open(arguments[2], "w") as stream:
            stream.write(text)


if __name__ == "__main__":
    main(sys.argv[1:])
