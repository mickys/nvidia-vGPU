use super::*;
use rounds_core::edge_desktop::Activity;
use serde_json::json;

#[derive(Default)]
struct FakeWorker {
    command: Vec<u8>,
}

impl FakeWorker {
    fn collect(&mut self, deadline: Instant) -> Result<Value, Failure> {
        assert!(deadline > Instant::now());
        query(
            &mut self.command,
            &b"{\"method\":\"Target.targetCreated\"}\0{\"id\":1,\"result\":{\"gpu\":{\"auxAttributes\":{\"maxMsaaSamples\":16}},\"modelName\":\"demo\"}}\0"[..],
        )
    }
}

fn request(start_id: u64) -> Value {
    json!({"observe":"activity","start_id":start_id})
}

fn sample() -> Value {
    json!({
        "boot":"boot1", "session_id":2,
        "profile_root":{"pid":100,"birth_filetime":20,"image":"edge"},
        "gpu_processes":[], "gpu_engine_and_dxgi":{"sample":1}
    })
}

#[test]
fn collects_system_info_for_the_managed_activity_request() {
    let mut launch = EdgeActivity::new(73, FakeWorker::default());
    let deadline = Instant::now() + Duration::from_secs(30);
    assert_eq!(
        launch
            .observe(request(74), sample(), deadline, FakeWorker::collect)
            .unwrap_err()
            .code,
        ErrorCode::BadRequest
    );
    assert!(launch.channel.command.is_empty());
    let reply = launch
        .observe(request(73), sample(), deadline, FakeWorker::collect)
        .unwrap();
    assert_eq!(
        launch.channel.command,
        b"{\"id\":1,\"method\":\"SystemInfo.getInfo\"}\0"
    );
    let report: Activity = serde_json::from_value(reply.clone()).unwrap();
    assert!(report.system_info.matches(73));
    assert_eq!(report.system_info.result["gpu"]["auxAttributes"]["maxMsaaSamples"], 16);
    assert_eq!(report.system_info.result["modelName"], "demo");
    assert_eq!(
        reply,
        launch
            .observe(request(73), sample(), deadline, |_, _| panic!("queried twice"))
            .unwrap()
    );
}

#[test]
fn rejects_partial_foreign_and_unbounded_cdp_replies() {
    for reply in [
        &b"{\"id\":1,\"result\":{} }"[..],
        &b"{\"id\":2,\"result\":{}}\0"[..],
        &b"{\"id\":1,\"error\":{}}\0"[..],
    ] {
        assert_eq!(query(io::sink(), reply).unwrap_err().code, ErrorCode::ToolFailed);
    }
    let long = vec![b'x'; MAX_REPLY_BYTES as usize + 1];
    assert_eq!(
        query(io::sink(), long.as_slice()).unwrap_err().code,
        ErrorCode::TooLarge
    );
}

#[test]
fn routes_the_bound_diagnostic_through_the_runner_client() {
    use rounds_core::edge_desktop::runner_activity;
    use rounds_core::runner_client::Client;
    use rounds_core::runner_session::response;
    use rounds_core::runner_wire::Frame;
    use std::io::Cursor;

    struct Transport {
        input: Cursor<Vec<u8>>,
        output: Vec<u8>,
    }
    impl Read for Transport {
        fn read(&mut self, data: &mut [u8]) -> io::Result<usize> {
            self.input.read(data)
        }
    }
    impl Write for Transport {
        fn write(&mut self, data: &[u8]) -> io::Result<usize> {
            self.output.write(data)
        }
        fn flush(&mut self) -> io::Result<()> {
            Ok(())
        }
    }

    let deadline = Instant::now() + Duration::from_secs(30);
    let mut launch = EdgeActivity::new(73, FakeWorker::default());
    let reply = launch
        .observe(request(73), sample(), deadline, FakeWorker::collect)
        .unwrap();
    let mut transport = Transport {
        input: Cursor::new(Vec::new()),
        output: Vec::new(),
    };
    let hello = json!({
        "protocol":1, "runner_tool_id":"a".repeat(12), "runner_sha256":"b".repeat(64),
        "windows_build":"26100.1", "boot_id":"a".repeat(32), "session_ids":{"console":2}, "work_volume":"W"
    });
    response(0, hello).write(transport.input.get_mut()).unwrap();
    response(1, reply.clone()).write(transport.input.get_mut()).unwrap();
    response(2, reply).write(transport.input.get_mut()).unwrap();
    let mut client = Client::connect(&mut transport, "c00000000000", |_| Ok(())).unwrap();
    assert_eq!(
        runner_activity(&mut client, 73, deadline).unwrap().system_info.result["modelName"],
        "demo"
    );
    assert_eq!(
        runner_activity(&mut client, 74, deadline).err().unwrap().kind(),
        io::ErrorKind::InvalidData
    );
    let mut outbound = transport.output.as_slice();
    Frame::read(&mut outbound).unwrap().unwrap(); // hello
    for start_id in [73, 74] {
        let Some(Frame::Request(frame)) = Frame::read(&mut outbound).unwrap() else {
            panic!("missing desktop request");
        };
        assert_eq!(frame["op"], "desktop");
        assert_eq!(frame["args"], request(start_id));
    }
}
