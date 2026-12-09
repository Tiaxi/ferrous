// SPDX-License-Identifier: GPL-3.0-or-later

use std::ffi::OsStr;

fn parse_enabled(value: Option<&OsStr>) -> bool {
    value.is_some_and(|raw| {
        let normalized = raw.to_string_lossy().trim().to_ascii_lowercase();
        !normalized.is_empty()
            && normalized != "0"
            && normalized != "false"
            && normalized != "off"
            && normalized != "no"
    })
}

pub fn heartbeat_trace_enabled() -> bool {
    cfg!(feature = "profiling-logs")
        && parse_enabled(std::env::var_os("FERROUS_PROFILE_HEARTBEAT_TRACE").as_deref())
}

#[cfg(test)]
mod tests {
    use std::ffi::OsStr;

    use super::parse_enabled;

    #[test]
    fn profile_heartbeat_trace_is_on_only_when_explicitly_enabled() {
        assert!(!parse_enabled(None));
        for (value, enabled) in [
            ("0", false),
            ("false", false),
            ("off", false),
            ("1", true),
            ("true", true),
            ("yes", true),
        ] {
            assert_eq!(parse_enabled(Some(OsStr::new(value))), enabled, "{value}");
        }
    }
}
