# SPDX-License-Identifier: MIT
from pathlib import Path
import re
import struct
import subprocess
import tempfile

root = Path(__file__).resolve().parent
with tempfile.TemporaryDirectory() as work, (root / "shaders.inc").open("w") as out:
    print("// Generated from the adjacent shaders by embed.py", file=out)
    for name in ("triangle.vert", "triangle.frag", "quad.vert", "quad.frag"):
        binary = Path(work) / "shader.spv"
        source = root/name
        options = []
        if name.endswith(".vert"):
            source = root/(name + ".hlsl")
            options = ["-D", "-S", "vert", "-e", "main"]
        subprocess.run(["glslangValidator", "-V", *options, "-o", binary, source], check=True)
        passes = ["--strip-debug"]
        if name == "quad.vert":
            passes += ["--convert-local-access-chains", "--eliminate-local-single-block",
                       "--eliminate-dead-code-aggressive"]
        subprocess.run(["spirv-opt", *passes, binary, "-o", binary], check=True)
        # Glslang emits an unused GLSL.std.450 import even for a constant
        # fragment shader. Drop it only when no instruction calls the set.
        assembly = subprocess.check_output(["spirv-dis", "--raw-id", binary], text=True)
        if not re.search(r"\bOpExtInst\b", assembly):
            assembly = re.sub(r'^.*OpExtInstImport "GLSL.std.450".*$', '', assembly, flags=re.M)
            subprocess.run(["spirv-as", "--target-env", "vulkan1.0", "-o", binary, "-"],
                           input=assembly, text=True, check=True)
        subprocess.run(["spirv-val", "--target-env", "vulkan1.0", binary], check=True)
        words = [f"0x{x:08x}" for x, in struct.iter_unpack("<I", binary.read_bytes())]
        print("static constexpr uint32_t " + name.replace(".", "_") + "[] = {", file=out)
        for i in range(0,len(words),8):
            print("    " + ", ".join(words[i:i+8]) + ",", file=out)
        print("};", file=out)

with tempfile.TemporaryDirectory() as work, (root / "cube.inc").open("w") as out:
    binary = Path(work) / "cube.spv"
    subprocess.run(["spirv-as", "--target-env", "vulkan1.0", "-o", binary,
                    root / "cube.vert.spvasm"], check=True)
    subprocess.run(["spirv-val", "--target-env", "vulkan1.0", binary], check=True)
    words = [f"0x{x:08x}" for x, in struct.iter_unpack("<I", binary.read_bytes())]
    print("// Generated from cube.vert.spvasm by embed.py", file=out)
    print("static constexpr uint32_t cube_vert[] = {", file=out)
    for i in range(0, len(words), 8):
        print("    " + ", ".join(words[i:i+8]) + ",", file=out)
    print("};", file=out)
