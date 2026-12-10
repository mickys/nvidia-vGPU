//! Typed productions for the remotely callable rounds grammar (DESIGN §4).
//! Each production describes both the tool schema and the argv construction.

use serde_json::{Map, Value, json};
use std::ffi::OsString;

#[derive(Clone, Copy)]
enum Kind {
    Word,
    Text,
    Integer(u32, u32),
    Choice(&'static [&'static str]),
    Flag,
    Words(usize),
    Findings,
}

use Kind::{Choice, Findings, Flag, Integer, Text, Word, Words};

#[derive(Clone, Copy)]
struct Argument {
    name: &'static str,
    option: Option<&'static str>,
    kind: Kind,
    required: bool,
}

const fn positional(name: &'static str, kind: Kind, required: bool) -> Argument {
    Argument {
        name,
        option: None,
        kind,
        required,
    }
}

const fn option(name: &'static str, kind: Kind, required: bool) -> Argument {
    Argument {
        name,
        option: Some(name),
        kind,
        required,
    }
}

const fn flag(name: &'static str) -> Argument {
    option(name, Flag, false)
}

const CARD: Kind = Integer(1, 999_999);
const PRIORITY: Kind = Integer(0, 9);
const SLOT: Kind = Choice(&["c01", "c02", "c03", "c04"]);

struct Production {
    name: &'static str,
    prefix: &'static str,
    args: &'static [Argument],
}

macro_rules! grammar {
    ($($name:ident => $prefix:literal $(, $arg:expr)*;)*) => {
        static GRAMMAR: &[Production] = &[$(Production {
            name: stringify!($name), prefix: $prefix, args: &[$($arg),*],
        }),*];
    };
}

grammar! {
    work_start => "work start", positional("card", CARD, true), option("ref", Word, false);
    work_status => "work status", positional("path", Word, false);
    work_list => "work list";
    work_drop => "work drop", positional("path", Word, true), flag("discard");
    build => "build", positional("tree", Word, true), option("profile", Word, true), flag("verify-repro"), flag("no-wait");
    build => "build --compare", positional("base", Word, true), positional("tree", Word, true), option("profile", Words(1), false);
    build => "build --which", positional("version", Word, true);
    toolchain_import => "toolchain import", positional("staging", Word, true), option("system-list", Word, true);
    toolchain_verify => "toolchain verify", positional("digest", Word, false);
    toolchain_list => "toolchain list";
    toolchain_mesa_prepare => "toolchain mesa-prepare", option("mode", Choice(&["attach", "standalone", "full"]), true),
        option("out", Word, true), option("mesa", Word, true), option("vkd3d", Word, true), option("recipe", Word, true);
    gate => "gate", positional("tree", Word, true), option("base", Word, false), option("card", CARD, false),
        option("suite", Words(1), false), flag("no-cache"), flag("no-step-cache"), flag("no-wait");
    submit => "submit", option("title", Text, true), option("card", CARD, false), option("path", Word, false);
    review => "review", positional("ref", Word, true), option("verdict", Choice(&["accepted", "changes"]), true),
        option("findings", Findings, true);
    review_show => "review show", positional("ref", Word, true);
    review_override => "review override", positional("tree", Word, true), option("reason", Text, true);
    merge => "merge", positional("refs", Words(1), true);
    merge => "merge", option("push", Flag, true);
    run => "run", positional("tree", Word, true), option("tests", Word, true), option("profile", Word, false),
        option("slot", SLOT, false), flag("cold"), option("priority", PRIORITY, false), flag("no-post"), flag("no-wait");
    run => "run", positional("tree", Word, true), option("card", CARD, true), option("profile", Word, false),
        option("slot", SLOT, false), flag("cold"), option("priority", PRIORITY, false), flag("no-post"), flag("no-wait");
    run => "run --batch", positional("refs", Words(2), true), option("priority", PRIORITY, false), flag("no-wait");
    queue_list => "queue list", flag("all");
    queue_priority => "queue priority", positional("job", Word, true), positional("priority", PRIORITY, true);
    queue_cancel => "queue cancel", positional("job", Word, true);
    queue_refs => "queue refs", option("card", CARD, false), flag("all");
    child_reset => "child reset", positional("slot", SLOT, true);
    child_start => "child start", positional("slot", SLOT, true);
    child_stop => "child stop", positional("slot", SLOT, true), flag("hard"), flag("require-clean");
    child_status => "child status", positional("slot", SLOT, true);
    child_runner_check => "child runner-check", positional("slot", SLOT, true), option("package", Word, false), flag("cycle");
    slot_define => "slot define", positional("slot", SLOT, true);
    slot_status => "slot status", positional("slot", SLOT, false);
    slot_quarantine_release => "slot quarantine-release", positional("slot", SLOT, true), option("reason", Text, true);
    custody_take => "custody take", option("reason", Text, true);
    custody_show => "custody show";
    host_admission_resume => "host-admission resume", option("reason", Text, true);
    base_build => "base build", option("recipe", Word, true), flag("publish"), flag("no-wait");
    base_publish => "base publish", positional("base-id", Word, true);
    base_list => "base list";
    result_show => "result show", positional("job", Word, true), option("candidate", Word, false);
    result_diff => "result diff", positional("job-a", Word, true), positional("job-b", Word, true), option("candidate", Word, false);
    result_post => "result post", positional("job", Word, true), option("card", CARD, false);
    result_verify => "result verify", positional("job", Word, true);
    gc => "gc", flag("apply");
    gc => "gc", option("report", Flag, true);
    migration_check => "migration check", flag("cutover"), option("tree", Word, false);
    migration_list => "migration list", flag("open"), option("tree", Word, false);
    status => "status";
    version => "version";
    self_install => "self install", positional("commit", Word, true);
    self_deploy_host => "self deploy-host";
    nvos_catalog_generate => "nvos catalog generate", flag("check"), option("path", Word, false);
    gen_list => "gen list";
    gen => "gen", positional("name", Word, true), flag("check"), option("path", Word, false);
}

impl Kind {
    fn schema(self) -> Value {
        match self {
            Word => json!({"type":"string","pattern":"^[^-]"}),
            Text => json!({"type":"string"}),
            Choice(values) => json!({"type":"string","enum":values}),
            Integer(minimum, maximum) => json!({"type":"integer","minimum":minimum,"maximum":maximum}),
            Flag => json!({"type":"boolean"}),
            Words(minimum) => json!({"type":"array","minItems":minimum,"items":Word.schema()}),
            Findings => json!({"type":"string","description":"UTF-8 findings text (up to 64 KiB)"}),
        }
    }
}

impl Production {
    fn schema(&self) -> Value {
        let properties: Map<_, _> = self
            .args
            .iter()
            .map(|arg| {
                (
                    arg.name.into(),
                    if arg.required && matches!(arg.kind, Flag) {
                        json!({"type":"boolean","const":true})
                    } else {
                        arg.kind.schema()
                    },
                )
            })
            .collect();
        let required: Vec<_> = self
            .args
            .iter()
            .filter(|arg| arg.required)
            .map(|arg| arg.name)
            .collect();
        json!({"type":"object","properties":properties,"required":required,"additionalProperties":false})
    }

    fn invocation(&self, arguments: &Map<String, Value>) -> Option<Invocation> {
        if arguments.keys().any(|key| !self.args.iter().any(|arg| arg.name == key)) {
            return None;
        }
        let mut argv: Vec<OsString> = self.prefix.split_ascii_whitespace().map(OsString::from).collect();
        let mut findings = None;
        for arg in self.args {
            let Some(value) = arguments.get(arg.name) else {
                if arg.required {
                    return None;
                }
                continue;
            };
            let word = |value: &Value| {
                value
                    .as_str()
                    .filter(|text| !text.is_empty() && !text.starts_with('-') && !text.contains('\0'))
                    .map(OsString::from)
            };
            let values = match arg.kind {
                Flag if value.as_bool()? => Vec::new(),
                Flag if !arg.required => continue,
                Flag => return None,
                Word => vec![word(value)?],
                Text => vec![value.as_str().filter(|text| !text.contains('\0'))?.into()],
                Choice(choices) => vec![value.as_str().filter(|text| choices.contains(text))?.into()],
                Integer(min, max) => {
                    let number = u32::try_from(value.as_u64()?).ok()?;
                    if !(min..=max).contains(&number) {
                        return None;
                    }
                    vec![number.to_string().into()]
                }
                Words(min) => {
                    let values = value.as_array()?;
                    if values.len() < min {
                        return None;
                    }
                    values.iter().map(word).collect::<Option<Vec<_>>>()?
                }
                Findings => {
                    findings = Some(value.as_str()?.to_owned());
                    vec!["<inline>".into()]
                }
            };
            let option = arg.option.map(|name| OsString::from(format!("--{name}")));
            if matches!(arg.kind, Words(_))
                && let Some(option) = option
            {
                for value in values {
                    argv.extend([option.clone(), value]);
                }
            } else {
                argv.extend(option);
                argv.extend(values);
            }
        }
        Some(Invocation { argv, findings })
    }
}

pub(super) struct Invocation {
    pub argv: Vec<OsString>,
    pub findings: Option<String>,
}

pub(super) fn invocation(name: &str, arguments: &Map<String, Value>) -> Option<Invocation> {
    GRAMMAR
        .iter()
        .filter(|production| production.name == name)
        .find_map(|production| production.invocation(arguments))
}

pub(super) fn tools() -> Vec<Value> {
    GRAMMAR
        .chunk_by(|a, b| a.name == b.name)
        .map(|productions| {
            let first = &productions[0];
            let input = if productions.len() == 1 {
                first.schema()
            } else {
                json!({"type":"object","anyOf":productions.iter().map(Production::schema).collect::<Vec<_>>()})
            };
            json!({"name":first.name,"description":format!("rounds {}",first.prefix),"inputSchema":input})
        })
        .collect()
}
