//! Correlate probe CPU phase windows with DxgKrnl scheduler observations.

use serde::Serialize;
use sha2::{Digest, Sha256};
use std::collections::{BTreeMap, BTreeSet};

use super::raw_etl;

const DXG: [u8; 16] = [
    0x5a, 0xc4, 0x2e, 0x80, 0x99, 0x1e, 0x83, 0x4b, 0x99, 0x20, 0x87, 0xc9, 0x82, 0x77, 0xba, 0x9d,
];
const DXGI: [u8; 16] = [
    0x36, 0xc0, 0x11, 0xca, 0x02, 0x01, 0x2d, 0x4a, 0xa6, 0xad, 0xf0, 0x3c, 0xfe, 0xd5, 0xd3, 0xc9,
];

#[derive(Debug, PartialEq, Eq)]
pub enum Error {
    Trace(&'static str),
    Journal(&'static str),
    DxgiStart,
    DxgiStop,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize)]
pub struct Row<T> {
    pub qpc: u64,
    pub record: u32,
    pub pid: u32,
    pub tid: u32,
    #[serde(flatten)]
    pub fields: T,
}

macro_rules! layout {
    ($name:ident, $size:literal, $($field:ident: $type:ident @ $offset:literal),+ $(,)?) => {
        #[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize)]
        pub struct $name { $(pub $field: $type),+ }

        impl $name {
            fn parse(payload: &[u8]) -> Option<Self> {
                let payload: &[u8; $size] = payload.try_into().ok()?;
                Some(Self {
                    $($field: <$type>::from_le_bytes(
                        payload.get($offset..)?.first_chunk().copied()?
                    )),+
                })
            }
        }
    };
}

layout!(Device, 60, owner: u64 @ 0, adapter: u64 @ 8, client: u32 @ 16, device: u64 @ 20);
layout!(Context, 64, device: u64 @ 0, node: u32 @ 8, context: u64 @ 44, thunk: u64 @ 52);
layout!(Blit, 88, hwnd: u64 @ 0, dma: u64 @ 8);
layout!(Submit, 44, context: u64 @ 0, queue_context: u64 @ 8, packet_type: u32 @ 16,
    submission_id: u64 @ 20, sequence: u32 @ 28, dma: u64 @ 32, quantum: u32 @ 40);
layout!(Interrupt, 52, context: u64 @ 0, packet_type: u32 @ 8, completion_id: u64 @ 12,
    sequence: u32 @ 20, interrupt: u32 @ 24, quantum: u32 @ 28, fault_va: u64 @ 32,
    fault_flags: u32 @ 40, fault_process: u64 @ 44);
layout!(Queue, 60, context: u64 @ 0, packet_type: u32 @ 8, sequence: u32 @ 12,
    bytes: u64 @ 16, allocations: u32 @ 24, patches: u32 @ 28, present: u32 @ 32,
    dma: u64 @ 36, queue_packet: u64 @ 44, progress_fence: u64 @ 52);
layout!(Present, 44, thunk: u32 @ 0, hwnd: u64 @ 4, source: u32 @ 12, interval: u32 @ 16,
    flags: u32 @ 20, status: u32 @ 24, src_alloc: u64 @ 28, dst_alloc: u64 @ 36);
layout!(DxgiBegin, 24, swapchain: u64 @ 0);
layout!(DxgiEnd, 4, status: u32 @ 0);

#[derive(Default)]
struct Events {
    devices: Vec<Row<Device>>,
    device_stops: Vec<Row<Device>>,
    contexts: Vec<Row<Context>>,
    context_stops: Vec<Row<Context>>,
    blits: Vec<Row<Blit>>,
    submits: Vec<Row<Submit>>,
    interrupts: Vec<Row<Interrupt>>,
    queues: Vec<Row<Queue>>,
    presents: Vec<Row<Present>>,
    dxgi_begin: Vec<Row<DxgiBegin>>,
    dxgi_end: Vec<Row<DxgiEnd>>,
}

#[derive(Debug, Serialize)]
pub struct Trace {
    pub trace_sha256: String,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub journal_sha256: Option<String>,
    pub qpc_hz: u64,
    pub first_qpc: u64,
    pub last_qpc: u64,
    pub boot_filetime: u64,
    pub events_lost: u32,
    pub buffers_lost: u32,
    pub unsupported: BTreeSet<(String, u16, u8, usize)>,
    pub gaps: Vec<String>,
}

fn decode(data: &[u8]) -> Result<(Events, Trace), Error> {
    let raw = raw_etl::read(data).map_err(Error::Trace)?;
    let mut trace = Trace {
        trace_sha256: format!("{:x}", Sha256::digest(data)),
        journal_sha256: None,
        qpc_hz: raw.qpc_hz,
        first_qpc: raw.first_qpc,
        last_qpc: raw.last_qpc,
        boot_filetime: raw.boot_filetime,
        events_lost: raw.events_lost,
        buffers_lost: raw.buffers_lost,
        unsupported: BTreeSet::new(),
        gaps: raw.gaps.into_iter().map(str::to_owned).collect(),
    };
    let mut events = Events::default();
    for event in raw.events {
        macro_rules! read {
            ($field:ident, $type:ident, $version:literal) => {
                if event.version == $version
                    && let Some(fields) = $type::parse(event.payload)
                {
                    events.$field.push(Row {
                        qpc: event.qpc,
                        record: event.record,
                        pid: event.pid,
                        tid: event.tid,
                        fields,
                    });
                    continue;
                }
            };
        }
        let provider = match event.provider {
            DXG => "802ec45a-1e99-4b83-9920-87c98277ba9d",
            DXGI => "ca11c036-0102-4a2d-a6ad-f03cfed5d3c9",
            _ => continue,
        };
        match (event.provider, event.id) {
            (DXG, 27) => read!(devices, Device, 2),
            (DXG, 28) => read!(device_stops, Device, 2),
            (DXG, 30) => read!(contexts, Context, 0),
            (DXG, 31) => read!(context_stops, Context, 0),
            (DXG, 166) => read!(blits, Blit, 0),
            (DXG, 175) => read!(submits, Submit, 1),
            (DXG, 177) => read!(interrupts, Interrupt, 1),
            (DXG, 178) => read!(queues, Queue, 1),
            (DXG, 184) => read!(presents, Present, 1),
            (DXGI, 42) => read!(dxgi_begin, DxgiBegin, 0),
            (DXGI, 43) => read!(dxgi_end, DxgiEnd, 0),
            _ => continue,
        }
        trace
            .unsupported
            .insert((provider.to_owned(), event.id, event.version, event.payload.len()));
    }
    if !trace.unsupported.is_empty() {
        trace.gaps.push("unsupported scheduler or DXGI event layouts".into());
    }
    Ok((events, trace))
}

/// Resolve a lifetime only if all changes through the query can be ordered.
/// A stop names a handle only, so an overlap permanently obscures generation identity.
fn live_start<'a, T>(
    starts: &'a [Row<T>],
    stops: &[Row<T>],
    tick: u64,
    handle: impl Fn(&T) -> u64,
    value: u64,
) -> Option<&'a Row<T>> {
    let mut changes: Vec<_> = starts
        .iter()
        .map(|row| (row, Some(row)))
        .chain(stops.iter().map(|row| (row, None)))
        .filter(|(row, _)| handle(&row.fields) == value && row.qpc <= tick)
        .collect();
    changes.sort_by_key(|(row, _)| row.qpc);
    let mut previous = None;
    let mut live = None;
    for (row, start) in changes {
        if row.qpc == tick || previous == Some(row.qpc) || (start.is_some() && live.is_some()) {
            return None;
        }
        live = start;
        previous = Some(row.qpc);
    }
    live
}

#[derive(Clone, Copy, Debug, Serialize)]
pub struct Window {
    pub begin_qpc: u64,
    pub end_qpc: u64,
    pub pid: u32,
    pub tid: u32,
}

impl Window {
    fn contains<T>(&self, row: &Row<T>) -> bool {
        (self.begin_qpc..=self.end_qpc).contains(&row.qpc) && (row.pid, row.tid) == (self.pid, self.tid)
    }
}

#[derive(Clone, Copy, Debug)]
pub enum Input<'a> {
    Journal { data: &'a [u8], frame: u64, phase: &'a str },
    DxgiBegin(u64),
}

#[derive(Clone, Copy, Debug, Serialize)]
pub struct JournalEdge<'a> {
    pub qpc: &'a str,
    pub qpc_hz: &'a str,
    pub pid: &'a str,
    pub tid: &'a str,
    pub frame: &'a str,
    pub phase: &'a str,
    pub edge: &'a str,
    pub hr: &'a str,
}

fn journal<'a>(
    data: &'a [u8],
    frame: u64,
    phase: &str,
    trace: &mut Trace,
) -> Result<(Window, Vec<JournalEdge<'a>>), Error> {
    if data.len() > 4 * 1024 * 1024 {
        return Err(Error::Journal("phase journal exceeds 4 MiB"));
    }
    trace.journal_sha256 = Some(format!("{:x}", Sha256::digest(data)));
    let complete = if data.ends_with(b"\n") {
        data
    } else {
        trace
            .gaps
            .push("phase journal ends in a partial record; using complete prefix".into());
        data.iter()
            .rposition(|&byte| byte == b'\n')
            .map_or(&[][..], |end| &data[..end])
    };
    if !complete.is_ascii() {
        return Err(Error::Journal("phase journal must be ASCII"));
    }
    let text = std::str::from_utf8(complete).map_err(|_| Error::Journal("phase journal must be ASCII"))?;
    let mut rows = Vec::new();
    let mut edges = Vec::new();
    let mut ticks = Vec::new();
    for line in super::split_lines(text) {
        let invalid = Error::Journal("invalid phase record");
        let fields = line
            .split_ascii_whitespace()
            .map(|field| field.split_once('=').ok_or(Error::Journal("invalid phase record")));
        let mut map = BTreeMap::new();
        for field in fields {
            let (key, value) = field?;
            if map.insert(key, value).is_some() {
                return Err(invalid);
            }
        }
        let get = |key| map.get(key).copied().ok_or(Error::Journal("invalid phase record"));
        if map.len() != 8 {
            return Err(invalid);
        }
        let row = JournalEdge {
            qpc: get("qpc")?,
            qpc_hz: get("qpc_hz")?,
            pid: get("pid")?,
            tid: get("tid")?,
            frame: get("frame")?,
            phase: get("phase")?,
            edge: get("edge")?,
            hr: get("hr")?,
        };
        let qpc = row
            .qpc
            .parse::<u64>()
            .map_err(|_| Error::Journal("invalid journal QPC"))?;
        let row_frame = row
            .frame
            .parse::<u64>()
            .map_err(|_| Error::Journal("invalid journal frame"))?;
        if row_frame == frame && row.phase == phase {
            edges.push((rows.len(), row, qpc));
        }
        rows.push(row);
        ticks.push(qpc);
    }
    let Some(first) = rows.first().filter(|row| row.phase == "run" && row.edge == "begin") else {
        return Err(Error::Journal("missing run begin"));
    };
    if !ticks.is_sorted()
        || rows
            .iter()
            .any(|row| (row.pid, row.tid, row.qpc_hz) != (first.pid, first.tid, first.qpc_hz))
    {
        return Err(Error::Journal("inconsistent journal clock or process/thread"));
    }
    if first.qpc_hz.parse() != Ok(trace.qpc_hz) || !(trace.first_qpc..=trace.last_qpc).contains(&ticks[0]) {
        return Err(Error::Journal("journal clock or run start is outside the trace"));
    }
    let (begin, end) = match edges.as_slice() {
        [(_, start, begin), (_, stop, end)] if start.edge == "begin" && stop.edge == "end" => (*begin, *end),
        [(index, start, begin)] if start.edge == "begin" => {
            if index.checked_add(1) != Some(rows.len()) {
                return Err(Error::Journal("journal continues after an unpaired phase begin"));
            }
            trace
                .gaps
                .push("phase has no return marker; window extends to last trace record".into());
            (*begin, trace.last_qpc)
        }
        _ => return Err(Error::Journal("missing or ambiguous phase edges")),
    };
    if begin >= end || end > trace.last_qpc {
        return Err(Error::Journal("phase window is empty or outside the trace"));
    }
    let window = Window {
        begin_qpc: begin,
        end_qpc: end,
        pid: first.pid.parse().map_err(|_| Error::Journal("invalid journal PID"))?,
        tid: first.tid.parse().map_err(|_| Error::Journal("invalid journal TID"))?,
    };
    Ok((window, edges.into_iter().map(|(_, row, _)| row).collect()))
}

fn trace_window(events: &Events, tick: u64) -> Result<Window, Error> {
    let mut starts = events.dxgi_begin.iter().filter(|row| row.qpc == tick);
    let start = starts.next().ok_or(Error::DxgiStart)?;
    if starts.next().is_some() {
        return Err(Error::DxgiStart);
    }
    let mut following: Vec<_> = events
        .dxgi_begin
        .iter()
        .map(|row| (row.qpc, row.pid, row.tid, false))
        .chain(events.dxgi_end.iter().map(|row| (row.qpc, row.pid, row.tid, true)))
        .filter(|&(qpc, pid, tid, _)| qpc > tick && (pid, tid) == (start.pid, start.tid))
        .collect();
    following.sort_unstable();
    let (end, _, _, stop) = following.first().copied().ok_or(Error::DxgiStop)?;
    if !stop || following.get(1).is_some_and(|next| next.0 == end) {
        return Err(Error::DxgiStop);
    }
    Ok(Window {
        begin_qpc: tick,
        end_qpc: end,
        pid: start.pid,
        tid: start.tid,
    })
}

#[derive(Debug, Serialize)]
pub struct Packet {
    pub queue: Row<Queue>,
    pub context_start: Option<Row<Context>>,
    pub device_start: Option<Row<Device>>,
    pub present_thunk_link: bool,
    pub blit_dma_links: Vec<Row<Blit>>,
    pub dma_submits: Vec<Row<Submit>>,
    pub dma_interrupts: Vec<Row<Interrupt>>,
    pub completion: Option<Row<Interrupt>>,
}

#[derive(Debug, Serialize)]
#[serde(rename_all = "snake_case")]
pub enum Status {
    Observed,
    Incomplete,
}

#[derive(Debug, Serialize)]
pub struct Report<'a> {
    pub trace: Trace,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub journal_edges: Option<Vec<JournalEdge<'a>>>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub trace_only: Option<bool>,
    pub cpu_window: Window,
    pub packets: Vec<Packet>,
    #[serde(flatten, skip_serializing_if = "Option::is_none")]
    pub present: Option<PresentSpan>,
    pub last_observed_phase_packet_completions: Vec<Row<Interrupt>>,
    pub last_observed_phase_packet_completions_by_cpu_end: Vec<Row<Interrupt>>,
    pub status: Status,
}

#[derive(Debug, Serialize)]
pub struct PresentSpan {
    pub dxgi_begin: Vec<Row<DxgiBegin>>,
    pub dxgi_end: Vec<Row<DxgiEnd>>,
    pub kernel_present: Vec<Row<Present>>,
    pub blits: Vec<Row<Blit>>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub present_packet_record: Option<u32>,
}

fn select<T: Copy>(rows: &[Row<T>], window: Window) -> Vec<Row<T>> {
    rows.iter().filter(|row| window.contains(*row)).copied().collect()
}

impl Events {
    fn context(&self, tick: u64, handle: u64) -> Option<&Row<Context>> {
        live_start(&self.contexts, &self.context_stops, tick, |c| c.context, handle)
    }

    fn device(&self, tick: u64, handle: u64) -> Option<&Row<Device>> {
        live_start(&self.devices, &self.device_stops, tick, |d| d.device, handle)
    }

    fn thunk_link(&self, window: Window, span: &PresentSpan, context: &Row<Context>, device: &Row<Device>) -> bool {
        if context.fields.thunk == 0 {
            return false;
        }
        let mut calls = span
            .kernel_present
            .iter()
            .filter(|row| window.contains(*row) && u64::from(row.fields.thunk) == context.fields.thunk);
        let Some(call) = calls.next() else {
            return false;
        };
        let tick = call.qpc;
        calls.next().is_none()
            && same_row(self.context(tick, context.fields.context), context)
            && same_row(self.device(tick, context.fields.device), device)
            && self
                .contexts
                .iter()
                .filter(|other| {
                    !std::ptr::eq(*other, context)
                        && other.pid == window.pid
                        && other.fields.thunk == context.fields.thunk
                        && other.qpc <= tick
                })
                .all(|other| {
                    self.context_stops.iter().any(|stop| {
                        stop.fields.context == other.fields.context && other.qpc < stop.qpc && stop.qpc < tick
                    })
                })
    }

    fn boundary(&self, queue: Row<Queue>, device: u64) -> Option<u64> {
        self.contexts
            .iter()
            .chain(&self.context_stops)
            .filter(|row| row.fields.context == queue.fields.context)
            .map(|row| row.qpc)
            .chain(
                self.devices
                    .iter()
                    .chain(&self.device_stops)
                    .filter(|row| row.fields.device == device)
                    .map(|row| row.qpc),
            )
            .filter(|&qpc| qpc > queue.qpc)
            .min()
    }
}

fn same_row<T>(candidate: Option<&Row<T>>, expected: &Row<T>) -> bool {
    candidate.is_some_and(|candidate| std::ptr::eq(candidate, expected))
}

fn completion(packet: &Packet, matching_queues: usize) -> Option<Row<Interrupt>> {
    let ([submit], [irq]) = (packet.dma_submits.as_slice(), packet.dma_interrupts.as_slice()) else {
        return None;
    };
    let s = submit.fields;
    let i = irq.fields;
    let q = packet.queue.fields;
    (matching_queues == 1
        && submit.qpc < irq.qpc
        && s.submission_id != 0
        && s.submission_id == i.completion_id
        && (q.dma == 0 || s.dma == 0 || q.dma == s.dma)
        && s.packet_type == 0
        && i.packet_type == 0
        && i.interrupt == 1
        && i.fault_va == 0
        && i.fault_flags == 0
        && i.fault_process == 0)
        .then_some(*irq)
}

fn correlate(events: &Events, window: Window, present: bool, trace: &mut Trace) -> (Vec<Packet>, Option<PresentSpan>) {
    let mut scoped = window;
    let gaps = &mut trace.gaps;
    let mut span = present.then(|| {
        let span = PresentSpan {
            dxgi_begin: select(&events.dxgi_begin, window),
            dxgi_end: select(&events.dxgi_end, window),
            kernel_present: select(&events.presents, window),
            blits: Vec::new(),
            present_packet_record: None,
        };
        match (span.dxgi_begin.as_slice(), span.dxgi_end.as_slice()) {
            ([start], [stop]) if start.qpc < stop.qpc => {
                scoped.begin_qpc = start.qpc;
                scoped.end_qpc = stop.qpc;
            }
            _ => gaps.push("missing or ambiguous DXGI Present span".into()),
        }
        PresentSpan {
            blits: select(&events.blits, scoped),
            ..span
        }
    });
    let mut queues = select(&events.queues, scoped);
    queues.sort_by_key(|row| row.qpc);
    if queues.is_empty() {
        gaps.push("no same-thread QueuePacket start in the CPU window".into());
    }
    let mut by_key = BTreeMap::<_, Vec<_>>::new();
    for row in &events.queues {
        by_key
            .entry((row.fields.context, row.fields.sequence))
            .or_default()
            .push(row.qpc);
    }
    let mut packets = Vec::new();
    for queue in queues {
        let tick = queue.qpc;
        let record = queue.record;
        let Queue {
            context: handle,
            sequence,
            dma,
            ..
        } = queue.fields;
        if tick == scoped.begin_qpc || tick == scoped.end_qpc {
            gaps.push(format!("queue record {record} shares a CPU boundary QPC"));
        }
        let context = events.context(tick, handle);
        let device = context.and_then(|c| events.device(tick, c.fields.device));
        let owned_pair = context
            .zip(device)
            .filter(|(c, d)| d.fields.owner == u64::from(scoped.pid) && c.pid == scoped.pid && d.qpc < c.qpc);
        if owned_pair.is_none() {
            gaps.push(format!("queue record {record} lacks a live owned context/device pair"));
        }
        let boundary = events.boundary(queue, context.map_or(0, |row| row.fields.device));
        let before_boundary = |qpc| boundary.is_none_or(|end| qpc < end);
        let in_packet = |qpc, ctx, seq| {
            handle != 0 && sequence != 0 && tick < qpc && before_boundary(qpc) && (ctx, seq) == (handle, sequence)
        };
        let mut packet = Packet {
            queue,
            context_start: context.copied(),
            device_start: device.copied(),
            present_thunk_link: owned_pair
                .zip(span.as_ref())
                .is_some_and(|((c, d), span)| events.thunk_link(scoped, span, c, d)),
            blit_dma_links: span
                .iter()
                .flat_map(|span| &span.blits)
                .filter(|row| dma != 0 && dma == row.fields.dma && row.qpc < tick)
                .copied()
                .collect(),
            dma_submits: events
                .submits
                .iter()
                .filter(|row| in_packet(row.qpc, row.fields.context, row.fields.sequence))
                .copied()
                .collect(),
            dma_interrupts: events
                .interrupts
                .iter()
                .filter(|row| in_packet(row.qpc, row.fields.context, row.fields.sequence))
                .copied()
                .collect(),
            completion: None,
        };
        let matching_queues = by_key
            .get(&(handle, sequence))
            .into_iter()
            .flatten()
            .filter(|&&qpc| before_boundary(qpc) && context.is_none_or(|row| qpc >= row.qpc))
            .count();
        packet.completion = completion(&packet, matching_queues);
        if packet.completion.is_none() {
            gaps.push(format!("queue record {record} has no unique client DMA completion"));
        }
        packets.push(packet);
    }
    if let Some(span) = span.as_mut() {
        let mut linked = packets.iter().filter(|packet| {
            packet.queue.fields.present == 1
                && packet.completion.is_some()
                && packet.present_thunk_link
                && (span.blits.is_empty() || packet.blit_dma_links.len() == 1)
        });
        if let (Some(packet), None) = (linked.next(), linked.next()) {
            span.present_packet_record = Some(packet.queue.record);
        } else {
            gaps.push("no unique Present-marked completed DMA packet with a Present context link".into());
        }
    }
    (packets, span)
}

fn latest(packets: &[Packet], limit: u64) -> Vec<Row<Interrupt>> {
    let completions = || {
        packets
            .iter()
            .filter_map(|packet| packet.completion)
            .filter(|row| row.qpc <= limit)
    };
    let latest = completions().map(|row| row.qpc).max();
    completions().filter(|row| Some(row.qpc) == latest).collect()
}

pub fn analyse<'a>(etl: &[u8], input: Input<'a>) -> Result<Report<'a>, Error> {
    let (events, mut trace) = decode(etl)?;
    let (window, journal_edges, present) = match input {
        Input::Journal { data, frame, phase } => {
            let (window, edges) = journal(data, frame, phase, &mut trace)?;
            (window, Some(edges), phase == "present")
        }
        Input::DxgiBegin(tick) => (trace_window(&events, tick)?, None, true),
    };
    let (packets, span) = correlate(&events, window, present, &mut trace);
    let all = latest(&packets, u64::MAX);
    let by_end = latest(&packets, window.end_qpc);
    if all.len() > 1 {
        trace.gaps.push("multiple completions share the final QPC".into());
    }
    if let (Some(edges), Some(span)) = (&journal_edges, &span)
        && let ([_, end], [stop]) = (edges.as_slice(), span.dxgi_end.as_slice())
    {
        let value = end
            .hr
            .strip_prefix("0x")
            .or_else(|| end.hr.strip_prefix("0X"))
            .unwrap_or(end.hr);
        let status = u64::from_str_radix(value, 16).map_err(|_| Error::Journal("invalid return status"))?;
        if status != u64::from(stop.fields.status) {
            trace.gaps.push("journal and DXGI return statuses differ".into());
        }
    }
    let status = if trace.gaps.is_empty() {
        Status::Observed
    } else {
        Status::Incomplete
    };
    Ok(Report {
        trace,
        trace_only: journal_edges.is_none().then_some(true),
        journal_edges,
        cpu_window: window,
        packets,
        present: span,
        last_observed_phase_packet_completions: all,
        last_observed_phase_packet_completions_by_cpu_end: by_end,
        status,
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde::Deserialize;

    #[derive(Deserialize)]
    struct Lifetime {
        qpc: u64,
        context: u64,
        device: Option<u64>,
    }

    fn lifetime(r: Lifetime) -> Row<Context> {
        Row {
            qpc: r.qpc,
            record: 0,
            pid: 0,
            tid: 0,
            fields: Context {
                context: r.context,
                device: r.device.unwrap_or_default(),
                node: 0,
                thunk: 0,
            },
        }
    }

    #[test]
    fn test_overlapping_handle_generations() {
        type Case = (Vec<Lifetime>, Vec<Lifetime>, u64, String, u64, Option<Lifetime>);
        let cases: Vec<Case> = serde_json::from_str(include_str!(
            "../../../../tests/fixtures/collectors/present_phase/generations.json"
        ))
        .unwrap();
        for (starts, stops, tick, field, handle, expected) in cases {
            assert_eq!(field, "context");
            let starts: Vec<_> = starts.into_iter().map(lifetime).collect();
            let stops: Vec<_> = stops.into_iter().map(lifetime).collect();
            assert_eq!(
                live_start(&starts, &stops, tick, |row| row.context, handle).copied(),
                expected.map(lifetime),
                "tick {tick}"
            );
        }
    }
    #[test]
    fn packet_and_completion_replay() {
        let etl = include_bytes!("../../../../tests/fixtures/collectors/present_phase/packet.etl");
        let journal = include_bytes!("../../../../tests/fixtures/collectors/present_phase/journal.txt");
        let trace_only = include_str!("../../../../tests/fixtures/collectors/present_phase/trace-only.json");
        let journal_expected = include_str!("../../../../tests/fixtures/collectors/present_phase/journal.json");
        for (input, expected) in [
            (Input::DxgiBegin(5_094_359_348), trace_only),
            (
                Input::Journal {
                    data: journal,
                    frame: 1,
                    phase: "present",
                },
                journal_expected,
            ),
        ] {
            let expected: serde_json::Value = serde_json::from_str(expected).unwrap();
            let report = analyse(etl, input).unwrap();
            assert_eq!(serde_json::to_value(report).unwrap(), expected);
        }
    }

    #[test]
    #[ignore = "requires the retained card 81 ETL copied into the run directory"]
    fn retained_card81_trace_replay() {
        let path =
            std::env::var_os("ROUNDS_PRESENT_PHASE_RETAINED").expect("path to the run-local copy of card 81's dxg.etl");
        let data = std::fs::read(path).unwrap();
        let (events, trace) = decode(&data).unwrap();
        assert_eq!(
            trace.trace_sha256,
            "c0aaeee97742a4a51cca978647fc1c249eaef466e3ed3d795d0aadb997f21e4a"
        );
        assert_eq!(
            (trace.qpc_hz, trace.first_qpc, trace.last_qpc),
            (100_000_000, 4_339_388_654, 6_266_845_970)
        );
        assert!(trace.gaps.is_empty());
        assert!(events.dxgi_begin.is_empty());
        assert!(matches!(
            analyse(&data, Input::DxgiBegin(trace.first_qpc)),
            Err(Error::DxgiStart)
        ));
    }
}
