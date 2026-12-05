use super::{Manifest, infra, oid, record};
use crate::local::error;
use crate::run::Edi;
use rounds_core::exchange::{Exchange, process};
use rounds_core::sha256;
use rounds_core::state::State;
use rounds_core::work::Error;
use serde::{Deserialize, Serialize};
use std::fs;
use std::io;
use std::path::Path;
use std::time::Duration;

const TIMEOUT: Duration = Duration::from_secs(300);
const TOOL_DIR: &str = "/usr/local/libexec/rounds";

// Bootstrap uses the coordinator's administrative SSH route: the host
// protocol's forced command needs an existing current binary.
const RECEIVE: &str = r#"
set -eu
root=$1
id=$2
expected=$3
is_id() { [[ $1 =~ ^[0-9a-f]{40}$ ]]; }
digest() { local row; row=$(sha256sum < "$1") && printf '%s\n' "${row%% *}"; }
is_id "$id"
[[ $expected =~ ^[0-9a-f]{64}$ ]]
mkdir -p -- "$root"
cd -- "$root"
exec 9>.deploy.lock
flock -x 9
[[ ! -L .incoming && ! -L .incoming/rounds ]]
mkdir -p -- .incoming
trap 'rm -f -- .incoming/rounds .current-next; rmdir -- .incoming 2>/dev/null || true' EXIT
cat > .incoming/rounds
if [[ $(digest .incoming/rounds) != "$expected" ]]; then
    echo "remote binary digest mismatch" >&2
    exit 2
fi
previous=
if [[ -L current ]]; then
    previous=$(readlink -- current)
    is_id "$previous"
    [[ -d $previous && ! -L $previous && -f $previous/rounds && ! -L $previous/rounds ]]
else
    [[ ! -e current ]]
fi
if [[ -e $id || -L $id ]]; then
    if [[ ! -d $id || -L $id || ! -f $id/rounds || -L $id/rounds ]] ||
       [[ $(digest "$id/rounds") != "$expected" ]]; then
        echo "installed remote binary digest mismatch" >&2
        exit 2
    fi
fi
if [[ $previous == "$id" ]]; then
    # A repeat deployment keeps the existing rollback version.
    for version in *; do
        if is_id "$version" && [[ $version != "$id" && -d $version && ! -L $version && -f $version/rounds && ! -L $version/rounds ]]; then
            previous=$version
        fi
    done
fi
for version in *; do
    if is_id "$version" && [[ $version != "$previous" && $version != "$id" && -d $version && ! -L $version ]]; then
        rm -f -- "$version/rounds"
        rmdir -- "$version"
    fi
done
if [[ ! -e $id ]]; then
    chmod 0555 -- .incoming/rounds
    sync -f -- .incoming
    mv -T -- .incoming "$id"
fi
rm -f -- .current-next
ln -s -- "$id" .current-next
mv -Tf -- .current-next current
sync -f -- .
printf '%s\n' "$expected"
"#;

#[derive(Serialize)]
pub(super) struct Deployment {
    pub(super) tool_id: String,
    sha256: String,
}

#[derive(Deserialize)]
struct Settings {
    edi: Option<Edi>,
}

pub(super) fn run(state: &State) -> Result<Deployment, Error> {
    let exe = std::env::current_exe()?.canonicalize()?;
    if let Some(installed) = crate::local::installed_root(&exe)
        && !crate::local::same_root(installed, state.tmp().parent().expect("workspace root"))?
    {
        return Err(error(2, "host deployment is refused in a rehearsal root"));
    }
    deploy_with(state, |config, id, digest, bytes, timeout| {
        let settings: Settings = toml::from_str(config).map_err(io::Error::other)?;
        let edi = settings.edi.unwrap_or_else(Edi::runner_check);
        edi.validate()?;
        // OpenSSH joins remote arguments as shell text. Quote the fixed
        // program and interpolate only validated lowercase hexadecimal IDs.
        let script = RECEIVE.replace('\'', "'\\''");
        let remote = format!(
            "exec /usr/bin/timeout --kill-after=5s 295s /bin/bash -c '{script}' rounds-deploy '{TOOL_DIR}' '{id}' '{digest}'"
        );
        let mut ssh = edi.ssh();
        ssh.arg(remote);
        process::run(ssh, vec!["self deploy-host".into()], bytes, timeout)
    })
}

fn deploy_with(
    state: &State,
    transfer: impl FnOnce(&str, &str, &str, &[u8], Duration) -> io::Result<Exchange>,
) -> Result<Deployment, Error> {
    let path = state.path("tool")?;
    let link = fs::read_link(path.join("current"))?;
    let id = link
        .to_str()
        .filter(|value| oid(value, 40))
        .ok_or_else(|| error(2, "invalid local current tool ID"))?;
    let directory = state.path(path.join(id))?;
    let manifest: Manifest = serde_json::from_slice(&fs::read(directory.join("MANIFEST.json"))?).map_err(infra)?;
    if manifest.schema != "rounds.tool/1" || manifest.tool_id != id {
        return Err(error(2, "invalid local tool manifest"));
    }
    let file = record(&directory, Path::new("rounds"))?;
    if !manifest.binaries.contains(&file) {
        return Err(error(2, "local binary digest mismatch"));
    }
    let bytes = fs::read(directory.join("rounds"))?;
    if sha256(bytes.as_slice())? != file.sha256 {
        return Err(error(2, "local binary changed during read"));
    }
    let config = fs::read_to_string(state.path(directory.join("config/rounds.toml"))?)?;
    let config_digest = sha256(config.as_bytes())?;
    if !manifest
        .config
        .iter()
        .any(|file| file.name == "rounds.toml" && file.sha256 == config_digest && file.bytes == config.len() as u64)
    {
        return Err(error(2, "local configuration digest mismatch"));
    }
    let report = transfer(&config, id, &file.sha256, &bytes, TIMEOUT).map_err(infra)?;
    match report.exit {
        Some(0) if report.stdout.as_deref().is_some_and(|text| text.trim() == file.sha256) => Ok(Deployment {
            tool_id: id.into(),
            sha256: file.sha256,
        }),
        Some(2) => Err(error(2, report.stderr.unwrap_or_default().trim())),
        _ => Err(infra(format!(
            "host deployment failed: {}",
            report.stderr.unwrap_or_default().trim()
        ))),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::self_tool::FileRecord;
    use crate::self_tool::tests::Fixture;
    use std::os::unix::fs::symlink;
    use std::path::PathBuf;
    use std::process::Command;

    const FIRST: &str = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
    const SECOND: &str = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
    const THIRD: &str = "cccccccccccccccccccccccccccccccccccccccc";

    fn record_local(fixture: &Fixture, id: &str, bytes: &[u8]) {
        let tool = fixture.root.join("tmp/tool");
        let directory = tool.join(id);
        fs::create_dir_all(directory.join("config")).unwrap();
        fs::write(directory.join("config/rounds.toml"), b"").unwrap();
        fs::write(directory.join("rounds"), bytes).unwrap();
        let manifest = Manifest {
            schema: "rounds.tool/1".into(),
            tool_id: id.into(),
            commit: id.into(),
            rust_toolchain: "rust".into(),
            binaries: vec![FileRecord {
                name: "rounds".into(),
                sha256: sha256(bytes).unwrap(),
                bytes: bytes.len() as u64,
            }],
            config: vec![FileRecord {
                name: "rounds.toml".into(),
                sha256: sha256(&b""[..]).unwrap(),
                bytes: 0,
            }],
        };
        fs::write(directory.join("MANIFEST.json"), serde_json::to_vec(&manifest).unwrap()).unwrap();
        fs::remove_file(tool.join("current")).unwrap();
        symlink(id, tool.join("current")).unwrap();
    }

    fn fake_host(remote: &Path, id: &str, digest: &str, bytes: &[u8], timeout: Duration) -> io::Result<Exchange> {
        let mut command = Command::new("/bin/bash");
        // The fake receiver uses Edi system tools.
        command.env("PATH", "/usr/bin:/bin");
        command
            .args(["-c", RECEIVE, "rounds-deploy"])
            .arg(remote)
            .args([id, digest]);
        process::run(command, vec!["local fake host".into()], bytes, timeout)
    }

    fn deploy(fixture: &Fixture, remote: &Path) {
        deploy_with(&fixture.state, |_, id, digest, bytes, timeout| {
            fake_host(remote, id, digest, bytes, timeout)
        })
        .unwrap_or_else(|err| panic!("fake deploy: {err:?}"));
    }

    #[test]
    fn host_refuses_bad_remote_digest_without_switching_current() {
        let fixture = Fixture::new();
        let remote = fixture.root.join("remote");
        record_local(&fixture, FIRST, b"old binary");
        deploy(&fixture, &remote);
        record_local(&fixture, SECOND, b"new binary");
        let refusal = deploy_with(&fixture.state, |_, id, digest, _, timeout| {
            fake_host(&remote, id, digest, b"nEw binary", timeout)
        })
        .err()
        .unwrap();
        assert_eq!(refusal.code, 2);
        assert!(refusal.reason.contains("remote binary digest mismatch"));
        assert_eq!(fs::read_link(remote.join("current")).unwrap(), Path::new(FIRST));
        assert!(!remote.join(SECOND).exists());
    }

    #[test]
    fn retention_keeps_current_and_previous_distinct_versions() {
        let fixture = Fixture::new();
        let remote = fixture.root.join("remote");
        for (id, bytes) in [(FIRST, b"one"), (SECOND, b"two"), (THIRD, b"new")] {
            record_local(&fixture, id, bytes);
            deploy(&fixture, &remote);
            assert_eq!(fs::read_link(remote.join("current")).unwrap(), Path::new(id));
            assert_eq!(fs::read(remote.join("current/rounds")).unwrap(), bytes);
        }
        deploy(&fixture, &remote);
        let mut versions: Vec<PathBuf> = fs::read_dir(&remote)
            .unwrap()
            .map(|entry| entry.unwrap().file_name().into())
            .filter(|name: &PathBuf| name.to_str().is_some_and(|value| oid(value, 40)))
            .collect();
        versions.sort();
        assert_eq!(versions, [Path::new(SECOND), Path::new(THIRD)]);
    }

    #[test]
    fn host_transport_timeout_maps_to_infra() {
        let fixture = Fixture::new();
        record_local(&fixture, FIRST, b"fake build");
        let error = deploy_with(&fixture.state, |_, _, _, _, timeout| {
            assert_eq!(timeout, Duration::from_secs(300));
            Err(io::Error::new(io::ErrorKind::TimedOut, "fake deploy timeout"))
        })
        .err()
        .unwrap();
        assert_eq!(error.code, 4);
        assert!(error.reason.contains("fake deploy timeout"));
    }

    #[test]
    fn changed_local_config_prevents_contacting_host() {
        let fixture = Fixture::new();
        record_local(&fixture, FIRST, b"recorded build");
        fs::write(
            fixture.root.join("tmp/tool").join(FIRST).join("config/rounds.toml"),
            b"modified",
        )
        .unwrap();
        let refusal = deploy_with(&fixture.state, |_, _, _, _, _| {
            panic!("unverified deploy contacted host")
        })
        .err()
        .unwrap();
        assert_eq!(refusal.code, 2);
    }

    #[test]
    fn host_refuses_existing_version_with_bad_digest() {
        let fixture = Fixture::new();
        let remote = fixture.root.join("remote");
        record_local(&fixture, FIRST, b"old binary");
        deploy(&fixture, &remote);
        record_local(&fixture, SECOND, b"new binary");
        fs::create_dir(remote.join(SECOND)).unwrap();
        fs::write(remote.join(SECOND).join("rounds"), b"bad binary").unwrap();
        let refusal = deploy_with(&fixture.state, |_, id, digest, bytes, timeout| {
            fake_host(&remote, id, digest, bytes, timeout)
        })
        .err()
        .unwrap();
        assert_eq!(refusal.code, 2);
        assert!(refusal.reason.contains("installed remote binary digest mismatch"));
        assert_eq!(fs::read_link(remote.join("current")).unwrap(), Path::new(FIRST));
    }
}
