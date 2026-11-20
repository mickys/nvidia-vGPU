#!/usr/bin/env python3
"""Check the in-process compiler ABI/SM4 adapter. No GPU device is opened."""
import ctypes as c
import json
from pathlib import Path
import struct
import subprocess

root = Path(__file__).resolve().parents[1]
word = c.c_uint32
class Signature(c.Structure):
    _fields_ = [('system_value',word),('reg',word),('mask',word)]
class Request(c.Structure):
    _fields_ = [(x,word) for x in ['size','abi','stage','sm','dwords','input_count','output_count','flags']] + [('code',c.POINTER(word)),('inputs',c.POINTER(Signature)),('outputs',c.POINTER(Signature))]
class Program(c.Structure):
    _fields_ = [(x,word) for x in ['size','abi','stage','sm','code_bytes','gprs','local_bytes','cb_mask']] + [('srv_mask',word*4),('sampler_mask',word),('buffer_mask',word*4),('sph',word*32),('code',c.c_void_p)]
assert c.sizeof(Request)==56 and c.sizeof(Program)==208
lib=c.CDLL(str(root/'build/mesa-nak-host/src/nouveau/compiler/libosvgpu-shader-compiler.so'))
compile_shader=lib.osvgpu_compiler_compile
compile_shader.argtypes=[c.POINTER(Request),c.POINTER(Program),c.c_char_p,word]
compile_shader.restype=c.c_int
free_shader=lib.osvgpu_compiler_free
free_shader.argtypes=[c.POINTER(Program)]

def request(path):
    blob=path.read_bytes(); parts={}
    for i in range(struct.unpack_from('<I',blob,28)[0]):
        offset=struct.unpack_from('<I',blob,32+i*4)[0]
        tag,size=struct.unpack_from('<4sI',blob,offset)
        parts[tag]=blob[offset+8:offset+8+size]
    raw=parts[b'SHDR']; tokens=(word*(len(raw)//4)).from_buffer_copy(raw)
    signatures=[]
    for key in [b'ISGN',b'OSGN']:
        data=parts[key]; count=struct.unpack_from('<I',data)[0]; entries=[]
        for i in range(count):
            _,_,sys,_,reg,mask=struct.unpack_from('<6I',data,8+24*i)
            entries.append(Signature(sys,reg,mask & 15))
        signatures.append((Signature*count)(*entries))
    req=Request(c.sizeof(Request),3,tokens[0]>>16,89,len(tokens),len(signatures[0]),len(signatures[1]),0,tokens,*signatures)
    return req,(tokens,*signatures)

fixtures=root/'build/shader-fixtures'; results=[]
for stage in ['vs','ps']:
    req,owned=request(fixtures/('colour.'+stage+'.dxbc'))
    out=Program();out.size=c.sizeof(out);out.abi=3;error=c.create_string_buffer(1024)
    status=compile_shader(c.byref(req),c.byref(out),error,len(error))
    assert status==0,(stage,status,error.value)
    assert c.string_at(out.code,out.code_bytes)==(fixtures/('colour.'+stage+'.code')).read_bytes(),stage+' code'
    assert bytes(out.sph)==(fixtures/('colour.'+stage+'.sph')).read_bytes(),stage+' header'
    before=out.code
    assert compile_shader(c.byref(req),c.byref(out),error,len(error))==-1
    assert out.code==before # refusal must preserve ownership of the old program
    results.append({'stage':stage,'code_bytes':out.code_bytes,'native_baseline_matches':True})
    free_shader(c.byref(out));assert not out.code and out.abi==3
    free_shader(c.byref(out)) # empty output may be released safely
    req.flags=1
    assert compile_shader(c.byref(req),c.byref(out),error,len(error))==0
    assert out.cb_mask==0 and c.string_at(out.code,out.code_bytes)==(fixtures/('colour.'+stage+'.code')).read_bytes()
    assert bytes(out.sph)==(fixtures/('colour.'+stage+'.sph')).read_bytes()
    free_shader(c.byref(out));req.flags=0
    for old_abi in [1,2]:
        req.abi=old_abi
        assert compile_shader(c.byref(req),c.byref(out),error,len(error))==-1
    req.abi=3
    owned[0][2]=0
    assert compile_shader(c.byref(req),c.byref(out),error,len(error))==-1
    assert not out.code
    print(stage,'adapter, ownership, ABI and malformed framing pass',flush=True)
for profile in ('ps_4_0', 'ps_4_1'):
    centroid = fixtures / f'noperspective-centroid.{profile}.dxbc'
    subprocess.run([str(root/'build/vkd3d-host/vkd3d-compiler'), '-x', 'hlsl',
                    '-b', 'dxbc-tpf', '-p', profile, '-e', 'ps_main',
                    str(root/'tests/shaders/noperspective-centroid.hlsl'),
                    '-o', str(centroid)], check=True)
    req, owned = request(centroid)
    out = Program()
    out.size = c.sizeof(out)
    out.abi = 3
    error = c.create_string_buffer(1024)
    status = compile_shader(c.byref(req), c.byref(out), error, len(error))
    assert status == 0 and out.code and not out.local_bytes, (profile, status, error.value)
    # NVC797_SPHV4T2_GENERIC_IMAP starts at bit 192. SCREEN_LINEAR is 3
    # in each of the four two-bit component fields of input register 0.
    assert out.sph[6] & 0xff == 0xff
    free_shader(c.byref(out))
    results.append({'noperspective_centroid_screen_linear': profile})
resource=fixtures/'constant.vs.dxbc'
subprocess.run([str(root/'build/vkd3d-host/vkd3d-compiler'),'-x','hlsl','-b','dxbc-tpf','-p','vs_4_0','-e','vs_main',str(root/'tests/shaders/constant.hlsl'),'-o',str(resource)],check=True)
req,owned=request(resource);out=Program();out.size=c.sizeof(out);out.abi=3;error=c.create_string_buffer(1024)
status=compile_shader(c.byref(req),c.byref(out),error,len(error))
assert status==-2 and not out.code and error.value,(status,error.value)
results.append({'unimplemented_resource_lowering_rejected':True})
# Opt-in compiler ABI only: runtime CB binding is still not implemented.
req.flags=1
status=compile_shader(c.byref(req),c.byref(out),error,len(error))
assert status==0 and out.code and out.cb_mask==1,(status,error.value,out.cb_mask)
assert out.code_bytes and out.code_bytes%16==0 and out.gprs>0
(fixtures/'constant.vs.cb.code').write_bytes(c.string_at(out.code,out.code_bytes))
(fixtures/'constant.vs.cb.sph').write_bytes(bytes(out.sph))
results.append({'bound_cb_compile_only':True,'cb_mask':out.cb_mask,
                'code_bytes':out.code_bytes,'gprs':out.gprs})
free_shader(c.byref(out));assert not out.code and out.cb_mask==0
for invalid_flags in (16, 0x80000000):
    req.flags=invalid_flags
    assert compile_shader(c.byref(req),c.byref(out),error,len(error))==-1
slot=fixtures/'constant-slot.vs.dxbc'
subprocess.run([str(root/'build/vkd3d-host/vkd3d-compiler'),'-x','hlsl','-b','dxbc-tpf',
               '-p','vs_4_0','-e','vs_main',str(root/'tests/shaders/constant-slot.hlsl'),'-o',str(slot)],check=True)
req,owned=request(slot);req.flags=1
status=compile_shader(c.byref(req),c.byref(out),error,len(error))
assert status==0 and out.cb_mask==8 and out.code,(status,error.value,out.cb_mask)
(fixtures/'constant-slot.vs.cb.code').write_bytes(c.string_at(out.code,out.code_bytes))
(fixtures/'constant-slot.vs.cb.sph').write_bytes(bytes(out.sph))
results.append({'nonzero_cb_register_preserved':3,'cb_mask':out.cb_mask,'code_bytes':out.code_bytes})
free_shader(c.byref(out))
for stage,mask in [('vs',8),('ps',2)]:
    shader=fixtures/('cbuf-draw.'+stage+'.dxbc')
    subprocess.run([str(root/'build/vkd3d-host/vkd3d-compiler'),'-x','hlsl','-b','dxbc-tpf',
                   '-p',stage+'_4_0','-e',stage+'_main',str(root/'tests/shaders/cbuf-draw.hlsl'),'-o',str(shader)],check=True)
    req,owned=request(shader);req.flags=1
    status=compile_shader(c.byref(req),c.byref(out),error,len(error))
    assert status==0 and out.cb_mask==mask and out.code,(stage,status,error.value,out.cb_mask)
    (fixtures/('cbuf-draw.'+stage+'.cb.code')).write_bytes(c.string_at(out.code,out.code_bytes))
    (fixtures/('cbuf-draw.'+stage+'.cb.sph')).write_bytes(bytes(out.sph))
    results.append({'gpu_cb_fixture':stage,'cb_mask':out.cb_mask,'code_bytes':out.code_bytes})
    free_shader(c.byref(out))
print('Opt-in bound-CB compile/usage-mask/ownership checks pass',flush=True)

# Frontend failure may leave its output pointing at already-freed SPIR-V.
# Repeated rejection must not double-free it or publish native output.
sampled=fixtures/'sampled.ps.dxbc'
subprocess.run([str(root/'build/vkd3d-host/vkd3d-compiler'),'-x','hlsl','-b','dxbc-tpf',
               '-p','ps_4_0','-e','ps_main',str(root/'tests/shaders/sampled.hlsl'),'-o',str(sampled)],check=True)
req,owned=request(sampled);req.flags=1
for attempt in range(16):
    status=compile_shader(c.byref(req),c.byref(out),error,len(error))
    assert status==-3 and not out.code and error.value,(status,error.value)
    free_shader(c.byref(out))
results.append({'frontend_failure_cleanup_repeated':16,'no_native_output':True})

(fixtures/'bridge-check.json').write_text(json.dumps(results,indent=2)+'\n')
print('Compiler bridge checks pass')

subprocess.run([str(root/'build/vkd3d-host/vkd3d-compiler'),'-x','hlsl','-b','dxbc-tpf',
               '-p','ps_4_0','-e','ps_main',str(root/'tests/shaders/textured-draw.hlsl'),
               '-o',str(fixtures/'textured-draw.ps.dxbc')],check=True)
req,owned=request(fixtures/'textured-draw.ps.dxbc');req.flags=3
status=compile_shader(c.byref(req),c.byref(out),error,len(error))
assert status==0 and out.code,(status,error.value)
assert list(out.srv_mask)==[8,0,0,0] and out.sampler_mask==32 and not any(out.buffer_mask)
(fixtures/'textured-draw.ps.code').write_bytes(c.string_at(out.code,out.code_bytes))
(fixtures/'textured-draw.ps.sph').write_bytes(bytes(out.sph))
print('Native t3/s5 texture compile and masks pass',flush=True)
free_shader(c.byref(out))

# Compile both stages of the exact GPU probe, not only its sampled pixel shader.
for name in ['textured-draw', 'vertex-id']:
    path=fixtures/(name+'.vs.dxbc')
    subprocess.run([str(root/'build/vkd3d-host/vkd3d-compiler'),'-x','hlsl','-b','dxbc-tpf',
                   '-p','vs_4_0','-e','vs_main',str(root/('tests/shaders/'+name+'.hlsl')),
                   '-o',str(path)],check=True)
    req,owned=request(path);req.flags=3
    for attempt in range(3):
        status=compile_shader(c.byref(req),c.byref(out),error,len(error))
        if name=='vertex-id':
            assert status==-2 and not out.code,(status,error.value)
        else:
            assert status==0 and out.code,(status,error.value)
            assert not out.cb_mask and not any(out.srv_mask) and not out.sampler_mask
            (fixtures/(name+'.vs.code')).write_bytes(c.string_at(out.code,out.code_bytes))
            (fixtures/(name+'.vs.sph')).write_bytes(bytes(out.sph))
        free_shader(c.byref(out))
print('Probe vertex shader compiles; unsupported draw parameters reject without panic',flush=True)
# The draw-ID contract is opt-in.
for draw_id in ('vertex-id', 'instance-id'):
    vertex_id=fixtures/(draw_id+'.vs.dxbc')
    subprocess.run([str(root/'build/vkd3d-host/vkd3d-compiler'),'-x','hlsl','-b','dxbc-tpf',
                   '-p','vs_4_0','-e','vs_main',str(root/'tests/shaders'/(draw_id+'.hlsl')),'-o',str(vertex_id)],check=True)
    req,owned=request(vertex_id);req.flags=3
    assert compile_shader(c.byref(req),c.byref(out),error,len(error))==-2
    assert not out.code
    req.flags=7
    assert compile_shader(c.byref(req),c.byref(out),error,len(error))==0,error.value
    assert out.code and not out.local_bytes and not out.cb_mask and not any(out.srv_mask)
    free_shader(c.byref(out))
    print(f'Zero-based {draw_id} opt-in passes')

# Buffer loads require explicit opt-in and no sampler descriptor.
buffer_shader=fixtures/'buffer-load.ps.dxbc'
subprocess.run([str(root/'build/vkd3d-host/vkd3d-compiler'),'-x','hlsl','-b','dxbc-tpf',
               '-p','ps_4_0','-e','ps_main',str(root/'tests/shaders/buffer-load.hlsl'),'-o',str(buffer_shader)],check=True)
req,owned=request(buffer_shader);req.flags=3
assert compile_shader(c.byref(req),c.byref(out),error,len(error))<0 and not out.code
req.flags=11
status=compile_shader(c.byref(req),c.byref(out),error,len(error))
assert status==0,(status,error.value)
assert list(out.buffer_mask)==[8,0,0,0]
assert out.code and out.srv_mask[0]==8 and not any(out.srv_mask[1:]) and not out.sampler_mask and not out.local_bytes
free_shader(c.byref(out))
print('Typed float buffer Load opt-in compiles at t3 without sampler')

# Unsigned typed buffers preserve integer loads before shader conversion.
uint_shader=fixtures/'buffer-load-uint.ps.dxbc'
subprocess.run([str(root/'build/vkd3d-host/vkd3d-compiler'),'-x','hlsl','-b','dxbc-tpf',
               '-p','ps_4_0','-e','ps_main',str(root/'tests/shaders/buffer-load-uint.hlsl'),'-o',str(uint_shader)],check=True)
req,owned=request(uint_shader);req.flags=3
assert compile_shader(c.byref(req),c.byref(out),error,len(error))<0 and not out.code
req.flags=15
status=compile_shader(c.byref(req),c.byref(out),error,len(error))
assert status==0,(status,error.value)
assert list(out.buffer_mask)==[8,0,0,0] and list(out.srv_mask)==[8,0,0,0]
assert out.code and not out.sampler_mask and not out.local_bytes
free_shader(c.byref(out))
print('Typed unsigned buffer Load compiles at t3 without sampler')

# The frontend can emit a helper call for fragment discard.
clip_shader=fixtures/'clip.ps.dxbc'
subprocess.run([str(root/'build/vkd3d-host/vkd3d-compiler'),'-x','hlsl','-b','dxbc-tpf',
                '-p','ps_4_0','-e','ps_main',str(root/'tests/shaders/clip.hlsl'),
                '-o',str(clip_shader)],check=True)
req,owned=request(clip_shader)
status=compile_shader(c.byref(req),c.byref(out),error,len(error))
assert status==0 and out.code and not out.local_bytes,(status,error.value)
free_shader(c.byref(out))
print('Fragment discard helper compiles to native code')

depth_shader=fixtures/'depth.ps.dxbc'
subprocess.run([str(root/'build/vkd3d-host/vkd3d-compiler'),'-x','hlsl','-b','dxbc-tpf',
                '-p','ps_4_0','-e','ps_main',str(root/'tests/shaders/depth.hlsl'),
                '-o',str(depth_shader)],check=True)
req,owned=request(depth_shader)
status=compile_shader(c.byref(req),c.byref(out),error,len(error))
assert status==0 and out.code and not out.local_bytes,(status,error.value)
free_shader(c.byref(out))
print('Scalar pixel depth output compiles to native code')
