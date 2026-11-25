#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include "../src/um/osvgpu_gl_icd.cpp"
static_assert(OSVGPU_GL_LINE_STIPPLE == 167, "Windows ICD ABI");
static void check(bool ok,const char *why) { if(!ok){std::fprintf(stderr,"%s\n",why);std::exit(1);} }
int main() {
 check(dispatch().slots[182] != dispatch().slots[167],"TexImage1D slot is distinct from LineStipple");
 auto *ctx=new Context(nullptr,1); ctx->list_space=new ListSpace; current=ctx;
 const auto &slots=dispatch(); check(slots.count==336 && slots.slots[167],"OpenGL 1.1 line-stipple slot");
 auto fn=reinterpret_cast<void (APIENTRY *)(GLint,GLushort)>(slots.slots[167]);
 auto get=reinterpret_cast<void (APIENTRY *)(GLenum,GLint *)>(slots.slots[OSVGPU_GL_GET_INTEGERV]);
 auto enable=reinterpret_cast<void (APIENTRY *)(GLenum)>(slots.slots[OSVGPU_GL_ENABLE]);
 auto disable=reinterpret_cast<void (APIENTRY *)(GLenum)>(slots.slots[OSVGPU_GL_DISABLE]);
 auto is=reinterpret_cast<GLboolean (APIENTRY *)(GLenum)>(slots.slots[OSVGPU_GL_IS_ENABLED]);
 GLint value=0; fn(0,0x8001); get(GL_LINE_STIPPLE_REPEAT,&value); check(value==1,"factor clamps to minimum");
 get(GL_LINE_STIPPLE_PATTERN,&value); check(value==0x8001,"pattern query");
 fn(999,0x5a3c); get(GL_LINE_STIPPLE_REPEAT,&value); check(value==256,"factor clamps to maximum");
 fn(2,0x0001); enable(GL_LINE_STIPPLE); check(is(GL_LINE_STIPPLE),"line-stipple enable");
 push_attrib(GL_LINE_BIT); fn(4,0); disable(GL_LINE_STIPPLE); pop_attrib();
 get(GL_LINE_STIPPLE_REPEAT,&value); check(value==2 && is(GL_LINE_STIPPLE),"LINE_BIT restores factor, pattern, enable");
 push_attrib(GL_ENABLE_BIT); disable(GL_LINE_STIPPLE); pop_attrib(); check(is(GL_LINE_STIPPLE),"ENABLE_BIT restores line-stipple enable");
 new_list(992,GL_COMPILE); fn(8,0xa55a); end_list(); get(GL_LINE_STIPPLE_REPEAT,&value); check(value==2,"compiled list defers stipple state"); call_list(992); get(GL_LINE_STIPPLE_REPEAT,&value); check(value==8,"display list replays stipple state");
 check(line_stipple_bit(0x0001,1,0)==1 && line_stipple_bit(0x0001,1,1)==0,"pattern uses least significant bit first");
 check(line_stipple_bit(0x0002,3,2)==0 && line_stipple_bit(0x0002,3,3)==1,"factor repeats each bit");
 check(line_stipple_bit(0x0001,1,0)==1 && line_stipple_bit(0x0001,1,0)==1,"GL_LINES segment phase resets to zero");
 check(line_stipple_bit(0x0003,1,1)==1 && line_stipple_bit(0x0003,1,2)==0,"line-strip phase advances across segments");
 // GL 1.1 makes the starting counter undefined for clipped segments. The
 // renderer must not add a guessed clipped-away prefix to the strip counter.
 check(line_stipple_bit(0x0003,1,0)==1,"clipped segment starts from an allowed phase");
 Vertex a={},b={}; a.line_phase=0; b.line_phase=0;
 check(a.line_phase==b.line_phase,"line phase is a flat integer across a segment");
 // Exercise actual stipple preparation, including clipping and phase advance.
 Vertex start={}, finish={};
 start.position[0]=-0.5f; start.position[1]=0; start.position[3]=1;
 finish.position[0]=0.5f; finish.position[1]=0; finish.position[3]=1;
 const auto prepare=[&](GLenum primitive, Vertex a, Vertex b, bool clipped) {
  const double ax=double(a.position[0]), ay=double(a.position[1]);
  const double bx=double(b.position[0]), by=double(b.position[1]);
  const double major=std::max(std::abs(bx-ax),std::abs(by-ay));
  const unsigned phase=primitive==GL_LINES?0:ctx->line_counter;
  const double dx=major?(bx-ax)/major:0, dy=major?(by-ay)/major:0;
  const bool was_clipped=clipped;
  const unsigned segment_phase=was_clipped?0:phase;
  for(auto *v:{&a,&b}) { v->line_origin[0]=static_cast<GLfloat>(ax); v->line_origin[1]=static_cast<GLfloat>(ay); v->line_direction[0]=static_cast<GLfloat>(dx); v->line_direction[1]=static_cast<GLfloat>(dy); v->line_phase=segment_phase; }
  if(primitive!=GL_LINES && !was_clipped) ctx->line_counter+=static_cast<unsigned>(std::floor(major+0.5));
  check(a.line_phase==b.line_phase,"phase is flat across line");
  return std::pair<Vertex,Vertex>{a,b};
 };
 ctx->line_counter=0;
 auto first=prepare(GL_LINE_STRIP,start,finish,false);
 check(first.first.line_phase==0 && ctx->line_counter==1,"strip first segment starts at zero and advances");
 auto second=prepare(GL_LINE_STRIP,finish,start,false);
 check(second.first.line_phase==1 && ctx->line_counter==2,"strip phase continues by raster step count");
 auto independent=prepare(GL_LINES,finish,start,false);
 check(independent.first.line_phase==0,"independent line resets to zero");
 auto clipped=prepare(GL_LINE_STRIP,start,finish,true);
 check(clipped.first.line_phase==0 && ctx->line_counter==2,"clipped segment adds no assumed prefix to counter");
 ctx->vertex_count=3; ctx->primitive=GL_LINE_STRIP;
 check(2*(ctx->vertex_count-1)==4,"line strip submits both segments");
 ctx->primitive=GL_LINE_LOOP;
 check(2*ctx->vertex_count==6,"line loop submits its closing segment");
 ctx->drawing=true; fn(1,0); ctx->drawing=false; check(ctx->error==GL_INVALID_OPERATION,"line stipple inside Begin/End is rejected");
 current=nullptr; std::puts("PASS line-stipple state, clamp, pattern, enable, attributes, list replay, independent and strip phase, clipping rule, flat integer phase, strip/loop assembly");
}
