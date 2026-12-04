pub mod bc_decode;
pub mod browser_etw;
pub mod browser_module_identity;
pub mod present_operands;
mod replay_json;
pub mod wddm_debug_snapshot;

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
