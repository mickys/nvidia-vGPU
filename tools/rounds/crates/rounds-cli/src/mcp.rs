//! Newline-delimited JSON-RPC over stdio. The scheduler owns authorization.

mod grammar;

use crate::local::{command_usage, error_document, json_output};
use rounds_core::work::Error;
use serde_json::{Map, Value, json};
use std::io::{self, BufRead, Write};
use std::path::Path;

pub(super) fn run(root: &Path) -> Result<u8, Error> {
    let stdin = io::stdin().lock();
    let mut stdout = io::stdout().lock();
    let mut exit_code = 0;
    for line in stdin.lines() {
        let line = line?;
        let response = match serde_json::from_str::<Value>(&line) {
            Ok(request) => respond(root, &request, &mut exit_code),
            Err(_) => Some(rpc_error(Value::Null, -32700, "Parse error")),
        };
        if let Some(response) = response {
            writeln!(stdout, "{response}")?;
            stdout.flush()?;
        }
    }
    Ok(exit_code)
}

fn rpc_error(id: Value, code: i32, message: &str) -> Value {
    json!({"jsonrpc":"2.0","id":id,"error":{"code":code,"message":message}})
}

fn respond(root: &Path, request: &Value, exit_code: &mut u8) -> Option<Value> {
    let id = request.get("id").cloned().unwrap_or(Value::Null);
    let Some(method) = request["method"].as_str().filter(|_| request["jsonrpc"] == "2.0") else {
        return Some(rpc_error(id, -32600, "Invalid Request"));
    };
    request.get("id")?; // Notifications have no reply.
    let params = &request["params"];
    let result = match method {
        "initialize" => {
            let version = params["protocolVersion"]
                .as_str()
                .filter(|version| matches!(*version, "2024-11-05" | "2025-03-26" | "2025-06-18"))
                .unwrap_or("2025-06-18");
            json!({
                "protocolVersion":version,
                "capabilities":{"tools":{}},
                "serverInfo":{"name":"rounds","version":env!("CARGO_PKG_VERSION")}
            })
        }
        "ping" => json!({}),
        "tools/list" => json!({"tools":grammar::tools()}),
        "tools/call" => {
            let empty = Map::new();
            let arguments = match params.get("arguments") {
                None => Some(&empty),
                Some(value) => value.as_object(),
            };
            let Some(invocation) = params["name"]
                .as_str()
                .zip(arguments)
                .and_then(|(name, arguments)| grammar::invocation(name, arguments))
            else {
                return Some(rpc_error(id, -32602, "Unknown tool or invalid arguments"));
            };
            let (output, is_error) = match super::serve::mcp_call(root, &invocation.argv, invocation.findings) {
                Ok(reply) => reply,
                Err(err) => {
                    if err.reason == super::serve::NO_SCHEDULER {
                        *exit_code = err.code;
                    }
                    let usage = command_usage(invocation.argv.first().and_then(|arg| arg.to_str()));
                    let Ok(output) = json_output(&error_document(&err, &usage)) else {
                        return Some(rpc_error(id, -32603, "Could not render command error"));
                    };
                    (output, true)
                }
            };
            if output.is_empty() {
                json!({"content":[]})
            } else {
                json!({"content":[{"type":"text","text":output}],"isError":is_error})
            }
        }
        _ => return Some(rpc_error(id, -32601, "Method not found")),
    };
    Some(json!({"jsonrpc":"2.0","id":id,"result":result}))
}
