pub mod bc_decode;
pub mod boot_gap;
pub mod boot_trace;
pub mod browser_etw;
pub mod browser_module_identity;
pub mod ci_bookmark;
pub mod d3d11_readback;
pub mod desktop_baseline;
pub mod desktop_paint_recovery;
pub mod dwm_memory_pools;
pub mod dwm_soak;
pub mod firefox_gpu_activity;
pub mod firefox_launch_boundary;
pub mod flip_order;
pub mod framebuffer_profile_pair;
pub mod logon_ddi_trace;
pub mod native_registry_receipt;
pub mod preempt_telemetry;
pub mod present_operands;
pub mod present_phase;
pub mod present_ratio;
pub mod raw_etl;
mod replay_json;
pub mod scissor_receipt;
pub mod strict_firefox;
#[cfg(unix)]
pub mod strict_firefox_adapter;
pub mod trace_reports;
pub mod tutorial07_bmp;
pub mod tutorial07_frames;
pub mod tutorial07_paired_frames;
pub mod umd_resource_requests;
pub mod va_history;
pub mod visible_canvas;
pub mod wddm_debug_snapshot;
pub mod wgl_identity;
pub mod wow64_native_run_identity;

/// Split decoded text using Python's str.splitlines() boundaries.
fn split_lines(mut text: &str) -> impl Iterator<Item = &str> {
    std::iter::from_fn(move || {
        if text.is_empty() {
            return None;
        }
        let Some((offset, separator)) = text.char_indices().find(|&(_, ch)| {
            matches!(
                ch,
                '\n' | '\r' | '\x0b' | '\x0c' | '\x1c'..='\x1e' | '\u{85}' | '\u{2028}' | '\u{2029}'
            )
        }) else {
            return Some(std::mem::take(&mut text));
        };
        let line = &text[..offset];
        text = &text[offset + separator.len_utf8()..];
        if separator == '\r' {
            text = text.strip_prefix('\n').unwrap_or(text);
        }
        Some(line)
    })
}

#[cfg(test)]
mod tests {
    use serde::de::DeserializeOwned;

    pub(super) fn recordings<T: DeserializeOwned>(cases: &str) -> impl Iterator<Item = T> {
        cases
            .lines()
            .map(|line| serde_json::from_str(line).expect("recorded case JSON"))
    }

    pub(super) fn replay_named<T: DeserializeOwned>(
        cases: &str,
        name: &str,
        case_name: impl Fn(&T) -> &str,
        mut replay: impl FnMut(T),
    ) {
        let mut matched = false;
        for case in recordings(cases).filter(|case| case_name(case) == name) {
            matched = true;
            replay(case);
        }
        assert!(matched, "recordings missing for {name}");
    }

    macro_rules! named_cases {
        ($replay:ident; $($case:ident),+ $(,)?) => {
            $(
                #[test]
                fn $case() {
                    $replay(stringify!($case));
                }
            )+
        };
    }

    pub(super) use named_cases;
}
