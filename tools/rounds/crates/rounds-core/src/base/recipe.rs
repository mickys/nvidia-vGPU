use serde::{Deserialize, Serialize};
use serde_json::Value;
use std::io;

const SCHEMA: &str = "rounds.base-recipe/1";

#[derive(Debug, Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
pub struct Recipe {
    schema: String,
    parent: String,
    pub(crate) windows: Windows,
    pub(crate) virtio_win: VirtioWin,
    runner: Runner,
    pub(crate) signing: Signing,
    pub(crate) autologon: Autologon,
    pub(crate) power: Power,
    pub(crate) registry: Vec<Registry>,
    #[serde(default, skip_serializing_if = "std::ops::Not::not")]
    pub(crate) disable_notifications: bool,
    #[serde(default, skip_serializing_if = "Browsers::is_empty")]
    pub(crate) browsers: Browsers,
}

#[derive(Debug, Default, Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
pub(crate) struct Browsers {
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub(crate) firefox: Option<Browser>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub(crate) edge: Option<Browser>,
}

impl Browsers {
    fn is_empty(&self) -> bool {
        self.firefox.is_none() && self.edge.is_none()
    }
}

/// A browser pin. With `installer` (Firefox only) the build installs that MSI before measuring.
#[derive(Debug, Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
pub(crate) struct Browser {
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub(crate) installer: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub(crate) installer_sha256: Option<String>,
    pub(crate) path: String,
    pub(crate) sha256: String,
}

impl Browser {
    fn pin(&self) -> super::BrowserPin {
        super::BrowserPin {
            path: self.path.clone(),
            sha256: self.sha256.clone(),
        }
    }
}

/// The Firefox MSI a recipe asks the build to install.
pub struct FirefoxInstaller<'a> {
    /// Host path of the MSI, below an input root.
    pub installer: &'a str,
    pub sha256: &'a str,
    /// Guest path of the installed `firefox.exe`.
    pub path: &'a str,
}

#[derive(Debug, Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
pub(crate) struct Windows {
    pub(crate) build: u32,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub(crate) ubr: Option<u32>,
}

#[derive(Debug, Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
pub struct VirtioWin {
    pub iso: String,
    pub sha256: String,
    pub(crate) balloon_driver_version: String,
}

#[derive(Debug, Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
pub(crate) struct Runner {
    tool_id: String,
}

#[derive(Debug, Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
pub(crate) struct Signing {
    pub(crate) testsigning: bool,
}

#[derive(Debug, Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
pub(crate) struct Autologon {
    pub(crate) user: String,
}

#[derive(Debug, Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
pub(crate) struct Power {
    fast_startup: bool,
}

#[derive(Debug, Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
pub(crate) struct Registry {
    pub(crate) hive: String,
    pub(crate) key: String,
    pub(crate) name: String,
    #[serde(rename = "type")]
    pub(crate) kind: RegistryType,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub(crate) value: Option<Value>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub(crate) absent: Option<bool>,
}

#[derive(Debug, Deserialize, Serialize)]
pub(crate) enum RegistryType {
    #[serde(rename = "REG_DWORD")]
    Dword,
    #[serde(rename = "REG_SZ")]
    Sz,
}

fn refusal(name: &str, problem: impl std::fmt::Display) -> io::Error {
    io::Error::new(io::ErrorKind::InvalidInput, format!("recipe {name}: {problem}"))
}

fn toml_refusal(name: &str, mut error: toml::de::Error) -> io::Error {
    // Without a source excerpt, TOML displays its deserialization key path.
    error.set_input(None);
    let diagnostic = error.to_string();
    let message = error.message();
    let table = diagnostic
        .strip_prefix(message)
        .and_then(|rest| rest.strip_prefix("\nin `"))
        .and_then(|rest| rest.strip_suffix("`\n"));
    let field = ["missing field `", "unknown field `"]
        .into_iter()
        .find_map(|prefix| message.strip_prefix(prefix)?.split_once('`').map(|(key, _)| key));
    let key = match (table, field) {
        (Some(table), Some(field)) => format!("{table}.{field}"),
        (Some(key), None) | (None, Some(key)) => key.into(),
        (None, None) => "TOML".into(),
    };
    refusal(name, format!("{key}: {message}"))
}

fn hex(value: &str, digits: usize) -> bool {
    value.len() == digits
        && value
            .bytes()
            .all(|byte| byte.is_ascii_digit() || matches!(byte, b'a'..=b'f'))
}

impl Recipe {
    pub fn parse(name: &str, contents: &str) -> io::Result<Self> {
        Self::validate_name(name)?;
        let recipe: Self = toml::from_str(contents).map_err(|error| toml_refusal(name, error))?;
        recipe.validate(name)?;
        Ok(recipe)
    }

    pub fn parse_canonical(name: &str, contents: &[u8]) -> io::Result<Self> {
        let recipe: Self = serde_json::from_slice(contents).map_err(|error| refusal(name, error))?;
        recipe.validate(name)?;
        if recipe.canonical()? != contents {
            return Err(refusal(name, "expected canonical JSON"));
        }
        Ok(recipe)
    }

    pub fn canonical(&self) -> io::Result<Vec<u8>> {
        Ok(serde_json::to_vec(&serde_json::to_value(self)?)?)
    }

    pub fn browsers(&self) -> super::Browsers {
        super::Browsers {
            firefox: self.browsers.firefox.as_ref().map(Browser::pin),
            edge: self.browsers.edge.as_ref().map(Browser::pin),
        }
    }

    pub fn firefox_installer(&self) -> Option<FirefoxInstaller<'_>> {
        let firefox = self.browsers.firefox.as_ref()?;
        Some(FirefoxInstaller {
            installer: firefox.installer.as_deref()?,
            sha256: firefox.installer_sha256.as_deref()?,
            path: &firefox.path,
        })
    }

    pub fn parent(&self) -> &str {
        &self.parent
    }

    pub fn runner_tool_id(&self) -> &str {
        &self.runner.tool_id
    }

    pub fn validate_name(name: &str) -> io::Result<()> {
        if !(1..=40).contains(&name.len())
            || name.starts_with('-')
            || !name
                .bytes()
                .all(|byte| byte.is_ascii_lowercase() || byte.is_ascii_digit() || byte == b'-')
        {
            return Err(refusal(name, "name: expected a lowercase recipe stem"));
        }
        Ok(())
    }

    fn validate(&self, name: &str) -> io::Result<()> {
        Self::validate_name(name)?;
        for (valid, problem) in [
            (self.schema == SCHEMA, "schema: expected rounds.base-recipe/1"),
            (
                super::base_id(&self.parent),
                "parent: expected b followed by four digits",
            ),
            (
                hex(&self.virtio_win.sha256, 64),
                "virtio_win.sha256: expected 64 hex digits",
            ),
            (hex(self.runner_tool_id(), 40), "runner.tool_id: expected 40 hex digits"),
            (!self.power.fast_startup, "power.fast_startup: expected false"),
        ] {
            if !valid {
                return Err(refusal(name, problem));
            }
        }
        for (browser, pin) in [("firefox", &self.browsers.firefox), ("edge", &self.browsers.edge)] {
            if let Some(pin) = pin
                && (!pin.path.as_bytes().first().is_some_and(u8::is_ascii_alphabetic)
                    || !pin.path.get(1..).is_some_and(|path| path.starts_with(":\\"))
                    || pin.path.contains('\0')
                    || !hex(&pin.sha256, 64))
            {
                return Err(refusal(
                    name,
                    format!("browsers.{browser}: expected absolute DOS path and 64 hex digits"),
                ));
            }
        }
        if let Some(edge) = &self.browsers.edge
            && (edge.installer.is_some() || edge.installer_sha256.is_some())
        {
            return Err(refusal(name, "browsers.edge.installer: only firefox has an installer"));
        }
        if let Some(firefox) = &self.browsers.firefox
            && (firefox.installer.is_some() || firefox.installer_sha256.is_some())
        {
            let installer = firefox.installer.as_deref().unwrap_or_default();
            if !installer.starts_with('/')
                || installer.contains('\0')
                || !installer
                    .get(installer.len().saturating_sub(4)..)
                    .is_some_and(|end| end.eq_ignore_ascii_case(".msi"))
            {
                return Err(refusal(
                    name,
                    "browsers.firefox.installer: expected an absolute host path to an .msi file",
                ));
            }
            if !hex(firefox.installer_sha256.as_deref().unwrap_or_default(), 64) {
                return Err(refusal(
                    name,
                    "browsers.firefox.installer_sha256: expected 64 hex digits",
                ));
            }
        }
        for (index, pin) in self.registry.iter().enumerate() {
            let problem = match (&pin.value, pin.absent) {
                _ if pin.hive != "HKLM" => "hive: expected HKLM",
                (value, absent)
                    if super::WINDOWS_UPDATE_VALUES.iter().any(|(key, name, fixed)| {
                        key[5..].eq_ignore_ascii_case(&pin.key)
                            && name.eq_ignore_ascii_case(&pin.name)
                            && (!matches!(pin.kind, RegistryType::Dword)
                                || absent.is_some()
                                || value.as_ref().is_some_and(|v| v.as_u64() != Some(u64::from(*fixed))))
                    }) =>
                {
                    "value: contradicts fixed Windows Update policy"
                }
                (Some(_), Some(_)) => "value: cannot be combined with absent",
                (None, Some(false)) => "absent: expected true",
                (Some(value), None)
                    if !match pin.kind {
                        RegistryType::Dword => value.as_u64().is_some_and(|number| u32::try_from(number).is_ok()),
                        RegistryType::Sz => value.is_string(),
                    } =>
                {
                    "value: does not match type"
                }
                _ => continue,
            };
            return Err(refusal(name, format!("registry[{index}].{problem}")));
        }
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const RECIPE: &str = include_str!("../../../../tests/fixtures/base/fake-recipe.toml");

    #[test]
    fn production_recipe_requires_installed_runner_tool_id() {
        let source = include_str!("../../../../bases/b0020-runner.toml");
        let ready = Recipe::parse("b0020-runner", source).unwrap();
        assert_eq!(ready.parent(), "b0023");
        assert_eq!(ready.runner_tool_id(), "926869c6844d891fcc9ef402be1adce7c56d62a4");
        assert!(ready.browsers().edge.is_some());
        assert!(ready.firefox_installer().is_some());

        let runner_pin = format!(r#"tool_id = "{}""#, ready.runner_tool_id());
        let placeholder = r#"tool_id = "<verified installed PT-19 tool ID>""#;
        for invalid in [placeholder, ""] {
            let fixture = source.replace(&runner_pin, invalid);
            let error = Recipe::parse("b0020-runner", &fixture).unwrap_err();
            assert!(error.to_string().contains("runner.tool_id"));
        }

        let wire = ready.canonical().unwrap();
        assert!(Recipe::parse_canonical("../b0020-runner", &wire).is_err());
        assert_eq!(
            Recipe::parse_canonical("another-name", &wire)
                .unwrap()
                .canonical()
                .unwrap(),
            wire
        );
    }

    #[test]
    fn contradictory_windows_update_registry_pin_is_refused() {
        let mut recipe = Recipe::parse("test", RECIPE).unwrap();
        let pin = recipe.registry.first_mut().unwrap();
        pin.key = r"system\currentcontrolset\services\usosvc".into();
        pin.name = "start".into();
        pin.kind = RegistryType::Dword;
        pin.value = Some(3.into());
        pin.absent = None;
        assert!(
            recipe
                .validate("test")
                .unwrap_err()
                .to_string()
                .contains("fixed Windows Update policy")
        );
        recipe.registry[0].value = Some(4.into());
        assert!(recipe.validate("test").is_ok());
    }

    #[test]
    fn rejects_missing_required_and_unknown_keys() {
        for line in RECIPE.lines().filter(|line| !line.is_empty()) {
            assert!(Recipe::parse("test", &RECIPE.replace(line, "")).is_err(), "{line}");
        }
        assert!(Recipe::parse("test", &format!("{RECIPE}set = true")).is_err());
    }

    #[test]
    fn rejects_conflicting_and_mistyped_registry_pins() {
        for extra in ["value = 1\nabsent = true", "value = '1'", "absent = false"] {
            assert!(Recipe::parse("test", &format!("{RECIPE}{extra}")).is_err(), "{extra}");
        }
    }

    #[test]
    fn refuses_unsupported_recipe_pins() {
        for (original, invalid, path) in [
            ("fast_startup = false", "fast_startup = true", "power.fast_startup"),
            ("HKLM", "HKCU", "registry[0].hive"),
        ] {
            let error = Recipe::parse("test", &RECIPE.replace(original, invalid)).unwrap_err();
            assert!(error.to_string().starts_with(&format!("recipe test: {path}: ")));
        }
    }

    #[test]
    fn toml_refusal_names_the_full_key() {
        for (original, replacement, path) in [
            ("build = 26300", "", "windows.build"),
            ("build = 26300", "build = 'wrong'", "windows.build"),
            (
                "build = 26300",
                "build = 26300\nunexpected = true",
                "windows.unexpected",
            ),
        ] {
            let error = Recipe::parse("test", &RECIPE.replace(original, replacement)).unwrap_err();
            assert!(
                error.to_string().starts_with(&format!("recipe test: {path}: ")),
                "{error}"
            );
        }
    }

    #[test]
    fn canonical_recipe_rejects_noncanonical_wire_encoding() {
        let bytes = Recipe::parse("test", RECIPE).unwrap().canonical().unwrap();
        let golden = r#"{"autologon":{"user":"micky"},"parent":"b0003","power":{"fast_startup":false},"registry":[{"hive":"HKLM","key":"SOFTWARE\\Policies\\Microsoft\\Windows NT\\Terminal Services","name":"fDenyTSConnections","type":"REG_DWORD"}],"runner":{"tool_id":"0123456789abcdef0123456789abcdef01234567"},"schema":"rounds.base-recipe/1","signing":{"testsigning":true},"virtio_win":{"balloon_driver_version":"100.103.104.30200","iso":"/mnt/support/virtio-win-0.1.302.iso","sha256":"303f7ae40dad495d6ae474fdc571df58958a4dbc5c37a522d80f9a203867949d"},"windows":{"build":26300}}"#;
        assert_eq!(bytes, golden.as_bytes());
        assert_eq!(
            Recipe::parse_canonical("test", &bytes).unwrap().canonical().unwrap(),
            bytes
        );
        assert!(Recipe::parse_canonical("test", &[bytes, vec![b'\n']].concat()).is_err());
    }
}

#[cfg(test)]
mod browser_tests {
    use super::*;

    #[test]
    fn recipes_keep_optional_browser_pins_and_reject_bad_digests() {
        let recipe = include_str!("../../../../tests/fixtures/base/fake-recipe.toml");
        let text = format!(
            "{recipe}\n[browsers.edge]\npath = 'C:\\Edge\\msedge.exe'\nsha256 = '{}'\n",
            "a".repeat(64)
        );
        let parsed = Recipe::parse("test", &text).unwrap();
        let canonical = parsed.canonical().unwrap();
        let round_trip = Recipe::parse_canonical("test", &canonical).unwrap();
        assert_eq!(round_trip.browsers.edge.unwrap().path, r"C:\Edge\msedge.exe");
        assert!(round_trip.browsers.firefox.is_none());
        assert!(Recipe::parse("test", &text.replace(&"a".repeat(64), "bad")).is_err());
    }

    fn firefox(extra: &str) -> String {
        format!(
            "{}\n[browsers.firefox]\n{extra}path = 'C:\\Program Files\\Mozilla Firefox\\firefox.exe'\nsha256 = '{}'\n",
            include_str!("../../../../tests/fixtures/base/fake-recipe.toml"),
            "a".repeat(64)
        )
    }

    #[test]
    fn firefox_installer_is_optional_and_survives_the_canonical_form() {
        let digest = "b".repeat(64);
        let plain = Recipe::parse("test", &firefox("")).unwrap();
        assert!(plain.firefox_installer().is_none());
        assert!(
            !String::from_utf8(plain.canonical().unwrap())
                .unwrap()
                .contains("installer")
        );

        let text = firefox(&format!(
            "installer = '/mnt/support/browsers/Firefox.msi'\ninstaller_sha256 = '{digest}'\n"
        ));
        let parsed = Recipe::parse("test", &text).unwrap();
        let round_trip = Recipe::parse_canonical("test", &parsed.canonical().unwrap()).unwrap();
        let installer = round_trip.firefox_installer().unwrap();
        assert_eq!(installer.installer, "/mnt/support/browsers/Firefox.msi");
        assert_eq!(installer.sha256, digest);
        assert_eq!(installer.path, r"C:\Program Files\Mozilla Firefox\firefox.exe");
        // The measured pin stays {path, sha256}: the installer keys never reach base.json.
        assert_eq!(
            serde_json::to_value(round_trip.browsers()).unwrap(),
            serde_json::json!({"firefox":{"path":installer.path,"sha256":"a".repeat(64)}})
        );
    }

    #[test]
    fn firefox_installer_refuses_incomplete_or_malformed_entries() {
        let digest = "b".repeat(64);
        for (extra, problem) in [
            (
                "installer = '/mnt/support/browsers/Firefox.msi'\n".to_owned(),
                "browsers.firefox.installer_sha256: expected 64 hex digits",
            ),
            (
                format!("installer_sha256 = '{digest}'\n"),
                "browsers.firefox.installer: expected an absolute host path to an .msi file",
            ),
            (
                format!("installer = '/mnt/support/browsers/Firefox.exe'\ninstaller_sha256 = '{digest}'\n"),
                "browsers.firefox.installer: expected an absolute host path to an .msi file",
            ),
            (
                format!("installer = 'browsers/Firefox.msi'\ninstaller_sha256 = '{digest}'\n"),
                "browsers.firefox.installer: expected an absolute host path to an .msi file",
            ),
            (
                "installer = '/mnt/support/browsers/Firefox.msi'\ninstaller_sha256 = 'B'\n".to_owned(),
                "browsers.firefox.installer_sha256: expected 64 hex digits",
            ),
        ] {
            let error = Recipe::parse("test", &firefox(&extra)).unwrap_err();
            assert_eq!(error.to_string(), format!("recipe test: {problem}"));
        }
        let edge = firefox("").replace("[browsers.firefox]", "[browsers.edge]\ninstaller = '/e.msi'");
        assert_eq!(
            Recipe::parse("test", &edge).unwrap_err().to_string(),
            "recipe test: browsers.edge.installer: only firefox has an installer"
        );
    }
}
