"""Extract the actual concatenated production HLSL string for compiler-only checks."""
import argparse
import json
from pathlib import Path
import re

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--source", type=Path, required=True)
parser.add_argument("--output", type=Path, required=True)
args = parser.parse_args()
text = args.source.read_text()
start = text.index("        const char source[] =", text.index("bool initialize_draw("))
end = text.index("        if (shader) {", start)
literals = re.finditer(r'"(?:\\.|[^"\\])*"|//[^\n]*|/\*.*?\*/', text[start:end], re.S)
shader = "".join(json.loads(item[0]) for item in literals if item[0].startswith('"'))
if "cbuffer Fragment" not in shader or "float4 blend_rgba_ps" not in shader:
    raise ValueError("Production fragment source was not identified")
args.output.parent.mkdir(parents=True, exist_ok=True)
args.output.write_text("static const char production_gl_shader[] = " + json.dumps(shader) + ";\n")
print(args.output.resolve())
