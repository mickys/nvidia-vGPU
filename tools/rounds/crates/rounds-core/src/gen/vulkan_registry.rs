use super::GenError;
use roxmltree::{Document, Node};
use std::collections::{BTreeMap, BTreeSet};

type Xml<'a> = Node<'a, 'a>;
type Alternatives<'a> = Vec<(u32, BTreeSet<&'a str>)>;

pub(super) fn children<'a>(node: Xml<'a>, name: &str) -> impl Iterator<Item = Xml<'a>> {
    node.children().filter(move |child| child.has_tag_name(name))
}

pub(super) fn vulkan_api(api: Option<&str>) -> bool {
    api.is_none_or(|value| value.split(',').any(|item| item == "vulkan"))
}

pub(super) struct Registry<'a> {
    pub root: Xml<'a>,
    pub first: BTreeMap<&'a str, &'a str>,
    pub core: BTreeMap<&'a str, (u32, u32)>,
    pub extensions: BTreeMap<&'a str, Xml<'a>>,
    pub providers: BTreeMap<&'a str, Vec<&'a str>>,
    pub conditions: BTreeMap<(&'a str, &'a str), Option<BTreeSet<&'a str>>>,
    pub header: Option<u32>,
    pub supplemented: bool,
}

fn name(node: Xml<'_>) -> Option<&str> {
    node.attribute("name").or_else(|| {
        children(node, "proto")
            .next()
            .and_then(|proto| children(proto, "name").next()?.text())
    })
}

fn attr<'a>(node: Xml<'a>, key: &str) -> Result<&'a str, GenError> {
    node.attribute(key)
        .ok_or_else(|| GenError::input(format!("missing {key}")))
}

fn combined<'a>(root: Xml<'a>, extra: Option<Xml<'a>>, section: &str) -> (Vec<Xml<'a>>, bool) {
    let mut nodes: Vec<_> = children(root, section)
        .flat_map(|node| node.children().filter(Node::is_element))
        .collect();
    let original = nodes.len();
    let present: BTreeSet<_> = nodes.iter().copied().map(name).collect();
    if let Some(extra) = extra {
        nodes.extend(
            children(extra, section)
                .flat_map(|node| node.children().filter(Node::is_element))
                .filter(|&node| !present.contains(&name(node))),
        );
    }
    let added = nodes.len() != original;
    (nodes, added)
}

fn number(text: &str) -> Result<u32, GenError> {
    text.parse()
        .map_err(|_| GenError::input(format!("invalid literal for int() with base 10: '{text}'")))
}

fn version(token: &str) -> Option<(&str, &str)> {
    let (prefix, pair) = token.rsplit_once("_VERSION_")?;
    if prefix != "VK"
        && !prefix
            .strip_prefix("VK_")
            .is_some_and(|part| !part.is_empty() && part.bytes().all(|byte| byte.is_ascii_uppercase()))
    {
        return None;
    }
    let (major, minor) = pair.split_once('_')?;
    [major, minor]
        .iter()
        .all(|s| !s.is_empty() && s.bytes().all(|b| b.is_ascii_digit()))
        .then_some((major, minor))
}

impl<'a> Registry<'a> {
    pub fn new(document: &'a Document<'a>, extra: Option<&'a Document<'a>>) -> Result<Self, GenError> {
        let root = document.root_element();
        let extra = extra.map(Document::root_element);
        let (commands, added_commands) = combined(root, extra, "commands");
        let (extensions, added_extensions) = combined(root, extra, "extensions");
        let mut registry = Self {
            root,
            first: BTreeMap::new(),
            core: BTreeMap::new(),
            extensions: BTreeMap::new(),
            providers: BTreeMap::new(),
            conditions: BTreeMap::new(),
            header: None,
            supplemented: added_commands || added_extensions,
        };
        for definition in root.descendants().filter(|n| {
            n.has_tag_name("type") && n.attribute("category") == Some("define") && vulkan_api(n.attribute("api"))
        }) {
            let text: String = definition
                .descendants()
                .filter(Node::is_text)
                .filter_map(|n| n.text())
                .collect();
            for (index, _) in text.match_indices("#define") {
                let tail = &text[index + "#define".len()..];
                if tail.starts_with(char::is_whitespace)
                    && let Some(tail) = tail.trim_start().strip_prefix("VK_HEADER_VERSION")
                    && tail.starts_with(char::is_whitespace)
                {
                    let digits: String = tail.trim_start().chars().take_while(char::is_ascii_digit).collect();
                    if !digits.is_empty() {
                        registry.header = Some(number(&digits)?);
                        break;
                    }
                }
            }
        }
        let mut aliases = BTreeMap::new();
        for command in commands.into_iter().filter(|n| vulkan_api(n.attribute("api"))) {
            let key = name(command).ok_or_else(|| GenError::input("missing command name"))?;
            if let Some(alias) = command.attribute("alias") {
                aliases.insert(key, alias);
            } else {
                let first = children(command, "param")
                    .next()
                    .and_then(|param| children(param, "type").next()?.text())
                    .ok_or_else(|| GenError::input("'NoneType' object has no attribute 'text'"))?;
                registry.first.insert(key, first);
            }
        }
        for (&key, &target) in &aliases {
            let resolved = resolve_alias(&aliases, target)?;
            let first = registry
                .first
                .get(resolved)
                .ok_or_else(|| GenError::input(format!("'{resolved}'")))?;
            registry.first.insert(key, first);
        }
        for feature in children(root, "feature").filter(|n| vulkan_api(n.attribute("api"))) {
            let v = attr(feature, "number")?;
            let (major, minor) = v
                .split_once('.')
                .ok_or_else(|| GenError::input(format!("invalid version: {v}")))?;
            let v = (number(major)?, number(minor)?);
            for command in requirements(feature, "command") {
                let key = attr(command, "name")?;
                registry
                    .core
                    .entry(key)
                    .and_modify(|current| *current = (*current).min(v))
                    .or_insert(v);
            }
        }
        for extension in extensions.into_iter().filter(|n| {
            n.attribute("supported")
                .is_some_and(|supported| vulkan_api(Some(supported)))
        }) {
            let key = attr(extension, "name")?;
            registry.extensions.insert(key, extension);
            for require in children(extension, "require").filter(|n| vulkan_api(n.attribute("api"))) {
                for command in children(require, "command") {
                    let command = attr(command, "name")?;
                    let providers = registry.providers.entry(command).or_default();
                    if !providers.contains(&key) {
                        providers.push(key);
                    }
                    let condition = registry
                        .conditions
                        .entry((command, key))
                        .or_insert_with(|| Some(BTreeSet::new()));
                    match require.attribute("depends").filter(|s| !s.is_empty()) {
                        None => *condition = None,
                        Some(depends) => {
                            if let Some(names) = condition {
                                names.extend(
                                    depends
                                        .split(|c: char| !c.is_ascii_alphanumeric() && c != '_')
                                        .filter(|s| s.starts_with("VK_") && s.len() > 3 && version(s).is_none()),
                                );
                            }
                        }
                    }
                }
            }
        }
        Ok(registry)
    }

    pub fn closure(&self, name: &'a str) -> Result<Alternatives<'a>, GenError> {
        self.closure_inner(name, &mut Vec::new())
    }

    fn closure_inner(&self, name: &'a str, active: &mut Vec<&'a str>) -> Result<Alternatives<'a>, GenError> {
        let extension = self
            .extensions
            .get(name)
            .ok_or_else(|| GenError::input(format!("unknown extension {name}")))?;
        if active.contains(&name) {
            return Ok(vec![]);
        }
        let Some(expression) = extension.attribute("depends").filter(|s| !s.is_empty()) else {
            return Ok(vec![(0, BTreeSet::from([name]))]);
        };
        active.push(name);
        let mut parser = Depends::new(expression, self, active)?;
        let mut options = parser.chain()?;
        if parser.peek().is_some() {
            return Err(GenError::input(format!("trailing tokens in depends: {expression}")));
        }
        active.pop();
        for (_, names) in &mut options {
            names.insert(name);
        }
        Ok(prune(options))
    }

    pub fn choose(&self, name: &'a str) -> Result<(u32, BTreeSet<&'a str>), GenError> {
        let (minor, mut names) = self
            .closure(name)?
            .into_iter()
            .next()
            .ok_or_else(|| GenError::input(format!("no way to satisfy {name}")))?;
        names.remove(name);
        Ok((minor, names))
    }
}

pub(super) fn requirements<'a>(node: Xml<'a>, kind: &str) -> impl Iterator<Item = Xml<'a>> {
    children(node, "require")
        .filter(|n| vulkan_api(n.attribute("api")))
        .flat_map(move |n| children(n, kind))
}

pub(super) fn resolve_alias<'a>(aliases: &BTreeMap<&'a str, &'a str>, mut name: &'a str) -> Result<&'a str, GenError> {
    for _ in 0..=aliases.len() {
        match aliases.get(name) {
            Some(target) => name = target,
            None => return Ok(name),
        }
    }
    Err(GenError::input(format!("alias cycle: {name}")))
}

fn prune(mut alternatives: Alternatives<'_>) -> Alternatives<'_> {
    alternatives.sort_by(|(a, x), (b, y)| (a, x.len(), x).cmp(&(b, y.len(), y)));
    let mut kept: Alternatives<'_> = Vec::new();
    for (minor, names) in alternatives {
        if !kept
            .iter()
            .any(|(old_minor, old_names)| *old_minor <= minor && old_names.is_subset(&names))
        {
            kept.push((minor, names));
        }
    }
    kept
}

struct Depends<'a, 'r> {
    tokens: std::iter::Peekable<std::vec::IntoIter<&'a str>>,
    expression: &'a str,
    registry: &'r Registry<'a>,
    active: &'r mut Vec<&'a str>,
}

impl<'a, 'r> Depends<'a, 'r> {
    fn new(expression: &'a str, registry: &'r Registry<'a>, active: &'r mut Vec<&'a str>) -> Result<Self, GenError> {
        let mut tail = expression;
        let mut tokens = Vec::new();
        while !tail.is_empty() {
            tail = tail.trim_start();
            let size = match tail.as_bytes().first() {
                Some(b'(' | b')' | b'+' | b',') => 1,
                _ => tail
                    .bytes()
                    .take_while(|b| b.is_ascii_alphanumeric() || *b == b'_')
                    .count(),
            };
            if size == 0 {
                return Err(GenError::input(format!("cannot parse depends: {expression}")));
            }
            tokens.push(&tail[..size]);
            tail = &tail[size..];
        }
        Ok(Self {
            tokens: tokens.into_iter().peekable(),
            expression,
            registry,
            active,
        })
    }

    fn peek(&mut self) -> Option<&'a str> {
        self.tokens.peek().copied()
    }

    fn next_token(&mut self) -> Result<&'a str, GenError> {
        self.tokens.next().ok_or_else(|| GenError::input("pop from empty list"))
    }

    fn term(&mut self) -> Result<Alternatives<'a>, GenError> {
        let token = self.next_token()?;
        if token == "(" {
            let value = self.chain()?;
            if self.next_token()? != ")" {
                return Err(GenError::input(format!("unbalanced depends: {}", self.expression)));
            }
            return Ok(value);
        }
        if let Some((major, minor)) = version(token) {
            if major != "1" {
                return Err(GenError::input(format!("unexpected version {token}")));
            }
            return Ok(vec![(number(minor)?, BTreeSet::new())]);
        }
        self.registry.closure_inner(token, self.active)
    }

    fn chain(&mut self) -> Result<Alternatives<'a>, GenError> {
        let mut value = self.term()?;
        while let Some(operator @ ("+" | ",")) = self.peek() {
            self.tokens.next();
            let other = self.term()?;
            value = if operator == "," {
                value.into_iter().chain(other).collect()
            } else {
                value
                    .iter()
                    .flat_map(|(a, x)| {
                        other
                            .iter()
                            .map(move |(b, y)| ((*a).max(*b), x.union(y).copied().collect()))
                    })
                    .collect()
            };
            value = prune(value);
        }
        Ok(value)
    }
}
