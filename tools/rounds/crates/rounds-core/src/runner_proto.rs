//! Rules shared by host and runner before operation argument validation.
use serde_json::Value;

pub fn upload_streams(op: &str, args: &Value) -> Option<u8> {
    match op {
        "put" => Some(0),
        "exec" if args["stdin"].is_object() => Some(3),
        _ => None,
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;

    #[test]
    fn upload_direction_depends_only_on_op_and_stdin_json_type() {
        for args in [
            json!({}),
            json!({"stdin":null}),
            json!({"stdin":"abc"}),
            json!({"stdin":[]}),
            json!([]),
            json!(null),
        ] {
            assert_eq!(upload_streams("exec", &args), None);
            assert_eq!(upload_streams("get", &args), None);
            assert_eq!(upload_streams("put", &args), Some(0));
        }
        for args in [json!({"stdin":{}}), json!({"stdin":{"sha256":5}})] {
            assert_eq!(upload_streams("exec", &args), Some(3));
        }
    }
}
