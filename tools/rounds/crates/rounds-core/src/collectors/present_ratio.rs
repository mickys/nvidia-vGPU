//! Offline measurement of the conservative #369 Present counter ratio.

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct CounterRead {
    pub before_ticks: u64,
    pub value: u64,
    pub after_ticks: u64,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct FrameMark {
    pub frame: u32,
    pub filetime_ms: u64,
}

#[derive(Debug, PartialEq, Eq)]
pub struct Measurement {
    pub start: [FrameMark; 2],
    pub end: [FrameMark; 2],
    pub counter_delta: u64,
    pub min_frames: u32,
    pub max_frames: u32,
}

impl Measurement {
    pub fn ratio_bounds(&self) -> [f64; 2] {
        [
            self.counter_delta as f64 / f64::from(self.max_frames),
            self.counter_delta as f64 / f64::from(self.min_frames),
        ]
    }
}

#[derive(Debug, PartialEq, Eq)]
pub enum Workload<'a> {
    Completed(Vec<FrameMark>),
    Failed { exit_code: i32, stdout: &'a str },
}

pub fn workload<'a>(exit: &str, stdout: &'a str) -> Result<Workload<'a>, &'static str> {
    let exit_code = exit.trim().parse().map_err(|_| "invalid workload exit")?;
    if exit_code != 0 {
        return Ok(Workload::Failed { exit_code, stdout });
    }
    let marks = stdout
        .lines()
        .filter_map(|line| line.strip_prefix("FrameMark Frame="))
        .map(|line| -> Result<_, &'static str> {
            let (frame, time) = line.split_once(" FileTimeMs=").ok_or("invalid frame mark")?;
            Ok(FrameMark {
                frame: frame.parse().map_err(|_| "invalid frame index")?,
                filetime_ms: time.parse().map_err(|_| "invalid frame time")?,
            })
        })
        .collect::<Result<Vec<_>, _>>()?;
    if marks.is_empty()
        || marks
            .windows(2)
            .any(|p| p[0].frame >= p[1].frame || p[0].filetime_ms > p[1].filetime_ms)
    {
        return Err("missing or unordered frame marks");
    }
    Ok(Workload::Completed(marks))
}

pub fn reads(csv: &str) -> Result<Vec<CounterRead>, &'static str> {
    csv.lines()
        .map(|line| -> Result<_, &'static str> {
            let fields: Vec<_> = line.split(',').collect();
            let &[before, value, after, "QWord"] = fields.as_slice() else {
                return Err("expected QWord counter read");
            };
            let parse = |text: &str| text.parse().map_err(|_| "invalid counter read");
            let read = CounterRead {
                before_ticks: parse(before)?,
                value: parse(value)?,
                after_ticks: parse(after)?,
            };
            if read.before_ticks > read.after_ticks {
                return Err("counter read timestamps reversed");
            }
            Ok(read)
        })
        .collect()
}

fn bracket(marks: &[FrameMark], read: CounterRead) -> Result<[FrameMark; 2], &'static str> {
    // The probe floors its timestamps to milliseconds. The whole preceding
    // millisecond must end before the read and the following one must start
    // after it, including when a registry read spans a frame mark.
    let before = marks
        .iter()
        .rev()
        .find(|mark| mark.filetime_ms < read.before_ticks / 10_000);
    let after = marks.iter().find(|mark| mark.filetime_ms > read.after_ticks / 10_000);
    Ok([
        *before.ok_or("no frame mark before read")?,
        *after.ok_or("no frame mark after read")?,
    ])
}

/// Compare the two explicitly selected registry reads, using adjacent probe
/// marks and no interpolation as in the original measurement report.
pub fn measure(marks: &[FrameMark], start: CounterRead, end: CounterRead) -> Result<Measurement, &'static str> {
    if start.before_ticks > start.after_ticks
        || start.after_ticks >= end.before_ticks
        || end.before_ticks > end.after_ticks
    {
        return Err("invalid measurement window");
    }
    let start_marks = bracket(marks, start)?;
    let end_marks = bracket(marks, end)?;
    let frame_count = |last: FrameMark, first: FrameMark| {
        last.frame
            .checked_sub(first.frame)
            .filter(|count| *count != 0)
            .ok_or("frame brackets overlap")
    };
    Ok(Measurement {
        start: start_marks,
        end: end_marks,
        counter_delta: end.value.checked_sub(start.value).ok_or("counter decreased")?,
        min_frames: frame_count(end_marks[0], start_marks[1])?,
        max_frames: frame_count(end_marks[1], start_marks[0])?,
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    macro_rules! fixture {
        ($name:literal) => {
            include_str!(concat!(
                "../../../../tests/fixtures/collectors/present_ratio/",
                $name
            ))
        };
    }

    #[test]
    fn recorded_windows() {
        let Workload::Completed(marks) = workload(fixture!("exit1.txt"), fixture!("out1.txt")).unwrap() else {
            panic!("first probe should complete");
        };
        let reads = reads(fixture!("reads.csv")).unwrap();
        let find = |tick| *reads.iter().find(|read| read.before_ticks == tick).unwrap();
        let result = measure(&marks, find(134407605571239596), find(134407605964075909)).unwrap();
        assert_eq!(result.start.map(|mark| mark.frame), [600, 660]);
        assert_eq!(result.end.map(|mark| mark.frame), [2940, 3000]);
        assert_eq!(
            (result.counter_delta, result.min_frames, result.max_frames),
            (1111, 2280, 2400)
        );
        let [lo, hi] = result.ratio_bounds();
        assert_eq!(format!("{lo:.4}–{hi:.4}"), "0.4629–0.4873");
        let Workload::Failed { exit_code, stdout } = workload(fixture!("exit2.txt"), fixture!("out2.txt")).unwrap()
        else {
            panic!("second probe should fail");
        };
        assert_eq!(exit_code, 1);
        assert!(stdout.contains("chain->SetFullscreenState(TRUE, output.Get())=0x887a0022"));
    }
}
