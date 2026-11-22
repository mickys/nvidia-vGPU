"""Check decoder against a fixture built from the recorder's C declarations."""
import importlib.util
from pathlib import Path
import subprocess
import tempfile

here = Path(__file__).resolve().parent
source = (here.parent / 'src/kmd/wddm.c').read_text()
types = source[source.index('#define OSVGPU_PREEMPT_RECORDS'):source.index('#define OSVGPU_WDDM_DEVICE_TAG')]
spec = importlib.util.spec_from_file_location('decoder', here / 'decode_preempt_telemetry.py')
decoder = importlib.util.module_from_spec(spec)
spec.loader.exec_module(decoder)
program = '''#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef int32_t LONG;
typedef int64_t LONG64;
typedef uint32_t ULONG;
typedef uint64_t ULONGLONG;
#define DECLSPEC_ALIGN(x) __attribute__((aligned(x)))
''' + types + '''
int main(void) {
    static osvgpu_preempt_capture c;
    c.version = 1;
    c.record_count = OSVGPU_PREEMPT_RECORDS;
    c.instance_id = 42;
    c.next_index = 1;
    c.records[0].state = 2;
    c.records[0].event = OSVGPU_PRE_ACCEPT;
    c.records[0].sequence = 1;
    c.records[0].request_generation = 7;
    c.records[0].request_fence = 9;
    fwrite(&c, 1, sizeof(c), stdout);
    return 0;
}
'''
with tempfile.TemporaryDirectory() as directory:
    cfile = Path(directory) / 'fixture.c'
    binary = Path(directory) / 'fixture'
    cfile.write_text(program)
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', str(cfile), '-o', str(binary)], check=True)
    data = subprocess.check_output([str(binary)])
assert len(data) == decoder.SIZE
result = decoder.decode(data)
assert result['complete'] and result['instance_id'] == 42
assert result['events'][0]['request_fence'] == 9
assert result['events'][0]['request_generation'] == 7
for offset, value in ((28, 1), (32, 1)):
    changed = bytearray(data)
    changed[offset] = value
    result = decoder.decode(changed)
    assert not result['complete'] and result['incomplete_reasons']
inflight = bytearray(data)
inflight[36] = 1
inflight[48] = 0
assert decoder.decode(inflight)['incomplete_reasons'] == ['inflight']
for changed in (data[:-1],
                data[:48] + bytes([3]) + data[49:],
                data[:40] + bytes([1]) + data[41:]):
    try:
        decoder.decode(changed)
    except ValueError:
        pass
    else:
        raise AssertionError('malformed snapshot accepted')
print('decoder: native C layout, incomplete status, malformed input passed')
