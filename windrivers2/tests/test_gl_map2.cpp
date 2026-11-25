#include <cstdio>
#include <cstdlib>
#include <climits>
#include "../src/um/osvgpu_gl_icd.cpp"
static void check(bool ok, const char *why) { if (!ok) { std::fprintf(stderr,"FAIL %s\n",why); std::exit(1); } }
int main() {
 auto *ctx=new Context(nullptr,1);ctx->list_space=new ListSpace;current=ctx;const auto &slots=dispatch().slots;
 auto d=reinterpret_cast<void(APIENTRY*)(GLenum,GLdouble,GLdouble,GLint,GLint,GLdouble,GLdouble,GLint,GLint,const GLdouble*)>(slots[222]);
 auto f=reinterpret_cast<void(APIENTRY*)(GLenum,GLfloat,GLfloat,GLint,GLint,GLfloat,GLfloat,GLint,GLint,const GLfloat*)>(slots[223]);
 auto qd=reinterpret_cast<void(APIENTRY*)(GLenum,GLenum,GLdouble*)>(slots[266]);
 auto qf=reinterpret_cast<void(APIENTRY*)(GLenum,GLenum,GLfloat*)>(slots[267]);
 auto qi=reinterpret_cast<void(APIENTRY*)(GLenum,GLenum,GLint*)>(slots[268]);
 const GLenum targets[]={GL_MAP2_COLOR_4,GL_MAP2_INDEX,GL_MAP2_NORMAL,GL_MAP2_TEXTURE_COORD_1,GL_MAP2_TEXTURE_COORD_2,GL_MAP2_TEXTURE_COORD_3,GL_MAP2_TEXTURE_COORD_4,GL_MAP2_VERTEX_3,GL_MAP2_VERTEX_4};
 const int comps[]={4,1,3,1,2,3,4,3,4};
 double input[8*8*6];float inputf[8*8*6];for(int i=0;i<384;++i)input[i]=inputf[i]=i+.25;
 for(int k=0;k<9;++k){int c=comps[k],us=c+3,vs=c+1; d(targets[k],-2,4,us*3,3,10,-5,vs,2,input);check(ctx->error==GL_NO_ERROR,"valid double definition");
  double out[80];std::fill_n(out,80,-77);qd(targets[k],GL_COEFF,out);
  for(int u=0;u<3;++u) for(int v=0;v<2;++v) for(int x=0;x<c;++x) {
   check(out[(u*2+v)*c+x]==input[u*us*3+v*vs+x],"u/v stride and canonical coefficient order");
  }
  check(out[3*2*c]==-77,"coeff query guard");
  GLint order[3]={-9,-9,-9};qi(targets[k],GL_ORDER,order);check(order[0]==3&&order[1]==2&&order[2]==-9,"typed two-order query");
  GLfloat domain[5]={};qf(targets[k],GL_DOMAIN,domain);check(domain[0]==-2&&domain[1]==4&&domain[2]==10&&domain[3]==-5,"typed domain query");
  f(targets[k],0,1,c*2,2,2,3,c,2,inputf);check(ctx->error==GL_NO_ERROR,"valid float definition");
  qd(targets[k],GL_COEFF,out);check(out[0]==inputf[0]&&out[c*2]==inputf[c*2],"float conversion and copied controls");
 }
 // Non-square list snapshots for every component width: payloads use four doubles per point.
 for(int k=0;k<9;++k){
  const int c=comps[k];double controls[24];for(int i=0;i<24;++i)controls[i]=100*k+i+0.125;
  double expected[24];std::copy_n(controls,24,expected);
  new_list(101+k,GL_COMPILE);d(targets[k],-1,2,3*c,2,3,7,c,3,controls);end_list();
  std::fill_n(controls,24,-1000);call_list(101+k);
  double output[25];std::fill_n(output,25,-77);qd(targets[k],GL_COEFF,output);
  for(int i=0;i<6*c;++i)check(output[i]==expected[i],"non-square copied list all target arities");
  check(output[6*c]==-77&&ctx->error==GL_NO_ERROR,"non-square coefficient output arity");
 }
 // Valid server enables must record in both list modes, including Map1 and Map2.
 GLuint enable_list=1000;
 const auto enable_lists=[&](GLenum cap){
  set_capability<true>(cap);new_list(enable_list,GL_COMPILE);set_capability<false>(cap);end_list();
  check(is_enabled(cap),"compile-only disable must defer");call_list(enable_list++);check(!is_enabled(cap),"compiled disable replays");
  new_list(enable_list,GL_COMPILE);set_capability<true>(cap);end_list();
  check(!is_enabled(cap),"compile-only enable must defer");call_list(enable_list++);check(is_enabled(cap),"compiled enable replays");
  set_capability<false>(cap);new_list(enable_list,GL_COMPILE_AND_EXECUTE);set_capability<true>(cap);end_list();
  check(is_enabled(cap),"compile-execute enable immediate");set_capability<false>(cap);call_list(enable_list++);check(is_enabled(cap),"compile-execute enable captured");
  new_list(enable_list,GL_COMPILE_AND_EXECUTE);set_capability<false>(cap);end_list();
  check(!is_enabled(cap),"compile-execute disable immediate");set_capability<true>(cap);call_list(enable_list++);check(!is_enabled(cap),"compile-execute disable captured");
 };
 for(GLenum cap:targets)enable_lists(cap);
 for(unsigned i=0;i<9;++i)enable_lists(GL_MAP1_COLOR_4+i);
 const GLenum server_caps[]={GL_DEPTH_TEST,GL_LIGHTING,GL_NORMALIZE,GL_CULL_FACE,GL_BLEND,GL_ALPHA_TEST,GL_FOG,GL_COLOR_MATERIAL,GL_TEXTURE_2D,GL_SCISSOR_TEST,GL_STENCIL_TEST};
 for(GLenum cap:server_caps)enable_lists(cap);
 for(unsigned i=0;i<light_count;++i)enable_lists(GL_LIGHT0+i);
 for(unsigned i=0;i<user_clip_planes;++i)enable_lists(GL_CLIP_PLANE0+i);
 const double precise=.100000000000123;double small[]={1,2,3,40,5,6,7,80,9,10,11,120};new_list(81,GL_COMPILE);d(GL_MAP2_VERTEX_3,precise,precise+1,6,2,-4,8,3,2,small);end_list();small[0]=99;
 call_list(81);double dom[5]={};qd(GL_MAP2_VERTEX_3,GL_DOMAIN,dom);check(dom[0]==precise&&dom[1]==precise+1&&dom[2]==-4&&dom[3]==8,"display list replays double domain");double co[13];std::fill_n(co,13,-77);qd(GL_MAP2_VERTEX_3,GL_COEFF,co);check(co[0]==1&&co[3]==40&&co[6]==7&&co[9]==10&&co[12]==-77,"display list owns coefficient snapshot and canonical row stride");
 push_attrib(GL_EVAL_BIT);d(GL_MAP2_VERTEX_3,2,4,3,1,5,8,3,1,small);pop_attrib();qd(GL_MAP2_VERTEX_3,GL_COEFF,co);check(co[0]==99,"EVAL bit preserves changed Map2 coefficients");
 GLfloat queryf[8]={};qf(GL_MAP2_VERTEX_3,GL_ORDER,queryf);check(queryf[0]==1&&queryf[1]==1,"EVAL bit preserves changed Map2 orders");
 GLdouble sentinel[8];std::fill_n(sentinel,8,-77);qd(0xdead,GL_COEFF,sentinel);check(ctx->error==GL_INVALID_ENUM&&sentinel[0]==-77,"invalid target leaves query output");ctx->error=GL_NO_ERROR;
 d(GL_MAP2_VERTEX_3,0,1,3,2,0,1,2,2,small);check(ctx->error==GL_INVALID_VALUE,"short v stride rejected");ctx->error=GL_NO_ERROR;
 d(GL_MAP2_VERTEX_3,0,1,3,2,0,1,3,9,small);check(ctx->error==GL_INVALID_VALUE,"oversize order rejected");ctx->error=GL_NO_ERROR;
 d(GL_MAP2_VERTEX_3,0,1,3,2,0,1,3,2,reinterpret_cast<const double*>(UINTPTR_MAX-7));check(ctx->error==GL_INVALID_VALUE,"pointer address overflow rejected");ctx->error=GL_NO_ERROR;
 ctx->drawing=true;d(GL_MAP2_VERTEX_3,0,1,3,1,0,1,3,1,small);check(ctx->error==GL_INVALID_OPERATION,"primitive guard");ctx->error=GL_NO_ERROR;ctx->drawing=false;
 auto *other=new Context(nullptr,1);other->list_space=new ListSpace;current=other;double defaults[5]={};qd(GL_MAP2_VERTEX_3,GL_DOMAIN,defaults);check(defaults[0]==0&&defaults[1]==1&&defaults[2]==0&&defaults[3]==1,"context-local defaults");current=ctx;delete other;
 current=nullptr;delete ctx;std::puts("PASS Map2 definitions, typed queries, strides, copied lists, guards and context state");
}
