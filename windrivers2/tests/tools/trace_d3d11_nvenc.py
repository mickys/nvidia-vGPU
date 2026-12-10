"""Import the captured device setup and post-entry KMT tail for nvenc_open_630."""
import argparse
import gzip
from pathlib import Path
import re
from trace2replay import emit, read_calls


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("evidence", type=Path)
    parser.add_argument("corpus", type=Path)
    args = parser.parse_args()
    args.corpus.mkdir(parents=True, exist_ok=True)
    for api in ("10.0", "11.1", "12.0", "12.1"):
        trace, = args.evidence.glob(f"run-*/n630/nvenc630-*/d3d11-{api}/trace.log")
        log = trace.read_text().splitlines()
        marker = log.index("CALL nvEncOpenEncodeSessionEx")
        tail = [int(m[1]) for line in log[marker+1:]
                if (m := re.match(r"^#(\d+) KMT ", line))]
        calls = read_calls(trace.parent)
        # Import setup as prerequisites for the live context and queue handles.
        # The recorder logs API return values only to a separate stdout stream.
        setup, = [c.number for c in calls if c.kind == "CreateDevice" and c.number < tail[0]]
        selected = [c for c in calls if c.number >= setup]
        fixture = f"/* Open entry precedes #{tail[0]}. Return boundary unobserved. */\n"
        fixture += emit(trace.parent, selected)
        path = args.corpus / f"630-d3d11-{api}.inc.gz"
        path.write_bytes(gzip.compress(fixture.encode(), mtime=0))
        print(f"{path.name} setup=#{setup} open-tail={tail} calls={len(selected)}")


if __name__ == "__main__":
    main()
