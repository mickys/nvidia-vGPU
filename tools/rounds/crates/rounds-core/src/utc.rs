//! UTC calendar conversion shared by host state and portable collectors.

use std::time::{Duration, SystemTime, UNIX_EPOCH};

pub(crate) fn utc_at(time: SystemTime) -> String {
    let elapsed = time.duration_since(UNIX_EPOCH).unwrap_or_default();
    let unix = elapsed.as_secs();
    // Convert days since the Unix epoch to a proleptic Gregorian date.
    let days = unix / 86400 + 719468;
    let era = days / 146097;
    let day = days % 146097;
    let year = (day - day / 1460 + day / 36524 - day / 146096) / 365;
    let ordinal = day - (365 * year + year / 4 - year / 100);
    let month = (5 * ordinal + 2) / 153;
    let date = ordinal - (153 * month + 2) / 5 + 1;
    let month = if month < 10 { month + 3 } else { month - 9 };
    let year = era * 400 + year + u64::from(month <= 2);
    format!(
        "{year:04}-{month:02}-{date:02}T{:02}:{:02}:{:02}Z",
        unix / 3600 % 24,
        unix / 60 % 60,
        unix % 60
    )
}

pub(crate) fn parse_utc_seconds(value: &str) -> Option<Duration> {
    let second = value.get(17..19)?.parse::<u64>().ok()?;
    let minute = value.get(14..16)?.parse::<u64>().ok()?;
    let hour = value.get(11..13)?.parse::<u64>().ok()?;
    let date = value.get(8..10)?.parse::<u64>().ok()?;
    let month = value.get(5..7)?.parse::<u64>().ok()?;
    let year = value.get(..4)?.parse::<u64>().ok()?;
    if year < 1970
        || !(1..=12).contains(&month)
        || !(1..=31).contains(&date)
        || hour >= 24
        || minute >= 60
        || second >= 60
    {
        return None;
    }
    // Invert the March-based Gregorian conversion in utc_at.
    let year = year - u64::from(month <= 2);
    let era = year / 400;
    let year = year % 400;
    let month = if month > 2 { month - 3 } else { month + 9 };
    let ordinal = (153 * month + 2) / 5 + date - 1;
    let days = era * 146097 + year * 365 + year / 4 - year / 100 + ordinal - 719468;
    let elapsed = Duration::from_secs(days * 86400 + hour * 3600 + minute * 60 + second);
    (utc_at(UNIX_EPOCH + elapsed) == value).then_some(elapsed)
}
