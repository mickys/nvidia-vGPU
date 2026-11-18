#!/usr/bin/env python3
"""Parse bounded ShaderCapture trace records and replay the native compiler on CPU."""
import argparse,ctypes as c,json,re,struct
from pathlib import Path

word=c.c_uint32
class Signature(c.Structure):
    _fields_=[(n,word) for n in ['system_value','reg','mask']]
class Request(c.Structure):
    _fields_=[(n,word) for n in ['size','abi','stage','sm','dwords','input_count','output_count','flags']]+[('code',c.POINTER(word)),('inputs',c.POINTER(Signature)),('outputs',c.POINTER(Signature))]
class Program(c.Structure):
    _fields_=[(n,word) for n in ['size','abi','stage','sm','code_bytes','gprs','local_bytes','cb_mask']]+[('srv_mask',word*4),('sampler_mask',word),('buffer_mask',word*4),('sph',word*32),('code',c.c_void_p)]

def captures(text):
    current=None
    for line in text.splitlines():
        m=re.search(r'ShaderCapture (.*?)\s+0x([0-9a-fA-F]{8})',line)
        if not m:continue
        key,value=m[1],int(m[2],16)
        if key=='begin':current={'begin':[value]};continue
        if current is None:continue
        current.setdefault(key,[]).append(value)
        if key!='end':continue
        record=current;current=None
        if record['begin']!=record['end']:continue
        try:
            count=record['dwords'][0];stage=record['stage'][0];tokens=record['token']
            ni,no=record['inputs'][0],record['outputs'][0]
            if not 2<=count<=512 or stage not in (0,1) or ni>32 or no>32:continue
            if len(tokens)!=count or tokens[1]!=count or tokens[0]>>16!=stage:continue
            signatures=[]
            for kind,n in [('input',ni),('output',no)]:
                rows=[record.get(kind+' '+field,[]) for field in ['sys','reg','mask']]
                if any(len(row)!=n for row in rows):raise ValueError('Incomplete signatures')
                signatures.append(list(zip(*rows)))
            yield {'pid':record['begin'][0],'stage':stage,'tokens':tokens,'inputs':signatures[0],'outputs':signatures[1],'guest_result':record['result'][0]}
        except (KeyError,ValueError,IndexError):continue

def write_dxbc(lib,item,path):
    class Code(c.Structure):
        _fields_=[('code',c.c_void_p),('size',c.c_size_t)]
    class Section(c.Structure):
        _fields_=[('tag',word),('data',Code)]
    names=['TEXCOORD','SV_Position','SV_ClipDistance','SV_CullDistance',
           'SV_RenderTargetArrayIndex','SV_ViewportArrayIndex','SV_VertexID',
           'SV_PrimitiveID','SV_InstanceID','SV_IsFrontFace','SV_SampleIndex']
    blobs=[]
    for output,kind in enumerate(['inputs','outputs']):
        sig=item[kind];data=bytearray(8+24*len(sig));struct.pack_into('<2I',data,0,len(sig),8)
        for i,(system,reg,mask) in enumerate(sig):
            if system>=len(names):return False
            name='SV_Target' if item['stage']==0 and output and not system else names[system]
            struct.pack_into('<6I',data,8+i*24,len(data),0 if system else reg,system,
                             1 if system>=4 else 3,reg,mask|(((~mask&15) if output else mask)<<8))
            data.extend(name.encode()+b'\0')
        blobs.append(bytes(data))
    blobs.append(struct.pack('<%dI'%len(item['tokens']),*item['tokens']))
    owned=[c.create_string_buffer(blob) for blob in blobs]
    sections=(Section*3)(*(Section(int.from_bytes(tag,'little'),Code(c.cast(buf,c.c_void_p),len(blob)))
        for tag,buf,blob in zip([b'ISGN',b'OSGN',b'SHDR'],owned,blobs)))
    serialize=lib.vkd3d_shader_serialize_dxbc
    serialize.argtypes=[c.c_size_t,c.POINTER(Section),c.POINTER(Code),c.POINTER(c.c_char_p)]
    serialize.restype=c.c_int;out=Code();messages=c.c_char_p()
    status=serialize(3,sections,c.byref(out),c.byref(messages))
    lib.vkd3d_shader_free_messages.argtypes=[c.c_char_p]
    lib.vkd3d_shader_free_messages(messages)
    if status<0:return False
    path.write_bytes(c.string_at(out.code,out.size))
    lib.vkd3d_shader_free_shader_code.argtypes=[c.POINTER(Code)]
    lib.vkd3d_shader_free_shader_code(c.byref(out));return True

def main():
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('trace',type=Path);p.add_argument('output',type=Path)
    p.add_argument('--library',type=Path,default=Path(__file__).resolve().parents[1]/'build/mesa-nak-host/src/nouveau/compiler/libosvgpu-shader-compiler.so')
    p.add_argument('--buffer-loads',action='store_true',help='Enable typed buffer loads as in the current UMD');p.add_argument('--zero-based-vertex-id',action='store_true',help='Compile for explicit hardware ID normalization contract')
    args=p.parse_args();args.output.mkdir(exist_ok=False)
    assert c.sizeof(Request)==56 and c.sizeof(Program)==208
    lib=c.CDLL(str(args.library));compile_fn=lib.osvgpu_compiler_compile
    compile_fn.argtypes=[c.POINTER(Request),c.POINTER(Program),c.c_char_p,word];compile_fn.restype=c.c_int
    lib.osvgpu_compiler_free.argtypes=[c.POINTER(Program)]
    seen=set();results=[]
    for item in captures(args.trace.read_text(errors='replace')):
        identity=json.dumps({k:item[k] for k in ['stage','tokens','inputs','outputs']},sort_keys=True)
        if identity in seen:continue
        seen.add(identity);index=len(results)
        tokens=(word*len(item['tokens']))(*item['tokens'])
        inputs=(Signature*len(item['inputs']))(*(Signature(*x) for x in item['inputs']))
        outputs=(Signature*len(item['outputs']))(*(Signature(*x) for x in item['outputs']))
        req=Request(c.sizeof(Request),3,item['stage'],89,len(tokens),len(inputs),len(outputs),3|(4 if args.zero_based_vertex_id else 0)|(8 if args.buffer_loads else 0),tokens,inputs,outputs)
        item['dxbc_written']=write_dxbc(lib,item,args.output/f'shader-{index}.dxbc')
        out=Program();out.size=c.sizeof(out);out.abi=3;error=c.create_string_buffer(4096)
        status=compile_fn(c.byref(req),c.byref(out),error,len(error))
        item.update(host_result=status,error=error.value.decode(errors='replace'),code_bytes=out.code_bytes,local_bytes=out.local_bytes,gprs=out.gprs)
        (args.output/f'shader-{index}.json').write_text(json.dumps(item,indent=2))
        (args.output/f'shader-{index}.tokens').write_bytes(bytes(tokens))
        if status==0:
            (args.output/f'shader-{index}.code').write_bytes(c.string_at(out.code,out.code_bytes))
            (args.output/f'shader-{index}.sph').write_bytes(bytes(out.sph))
        lib.osvgpu_compiler_free(c.byref(out));results.append({'index':index,'stage':item['stage'],'host_result':status,'error':item['error']})
    (args.output/'results.json').write_text(json.dumps(results,indent=2));print(json.dumps(results,indent=2))
    if not results:raise SystemExit('No complete bounded shader captures')
if __name__=='__main__':main()
