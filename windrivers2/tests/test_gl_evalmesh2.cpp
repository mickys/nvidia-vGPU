#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <climits>
#include "../src/um/osvgpu_gl_icd.cpp"
static void check(bool ok,const char *why){if(!ok){std::fprintf(stderr,"FAIL %s\n",why);std::exit(1);}}
struct DrawTrace {GLenum primitive;UINT count;Vertex vertices[64];};
static DrawTrace trace[32];static unsigned trace_count;static bool tracing,trace_overflow;
extern "C" __attribute__((no_instrument_function)) void __cyg_profile_func_enter(void *function,void *) {
 if(!tracing||function!=reinterpret_cast<void*>(end_draw)||!current||!current->vertex_count)return;
 if(trace_count>=32||current->vertex_count>64){trace_overflow=true;return;}
 auto &draw=trace[trace_count++];draw.primitive=current->primitive;draw.count=current->vertex_count;
 for(UINT i=0;i<draw.count;++i)draw.vertices[i]=current->vertices[i];
}
extern "C" __attribute__((no_instrument_function)) void __cyg_profile_func_exit(void *,void *){}
static void start_trace(){trace_count=0;trace_overflow=false;current->error=GL_NO_ERROR;current->vertex_count=0;tracing=true;}
static double coordinate(const EvaluatorGrid &g,GLint i){if(i==0)return g.first;if(i==g.segments)return g.last;return g.first+double(i)/g.segments*(g.last-g.first);}
static void reference_mesh(GLenum mode,GLint a,GLint b,GLint c,GLint d){
 if(b<a||d<c)return;
 auto point=[](int64_t i,int64_t j){eval_coord2d(coordinate(current->grid2[0],GLint(i)),coordinate(current->grid2[1],GLint(j)));};
 if(mode==GL_POINT){begin(GL_POINTS);for(int64_t j=c;j<=d;++j)for(int64_t i=a;i<=b;++i)point(i,j);end();}
 else if(mode==GL_LINE){for(int64_t j=c;j<=d;++j){begin(GL_LINE_STRIP);for(int64_t i=a;i<=b;++i)point(i,j);end();}for(int64_t i=a;i<=b;++i){begin(GL_LINE_STRIP);for(int64_t j=c;j<=d;++j)point(i,j);end();}}
 else for(int64_t j=c;j<d;++j){begin(GL_QUAD_STRIP);for(int64_t i=a;i<=b;++i){point(i,j);point(i,j+1);}end();}
}
static DrawTrace actual[32];
static void compare_mesh(GLenum mode,GLint a,GLint b,GLint c,GLint d){
 start_trace();eval_mesh2(mode,a,b,c,d);tracing=false;check(!trace_overflow&&!current->drawing,"bounded complete mesh trace");unsigned count=trace_count;
 for(unsigned i=0;i<count;++i) {actual[i]=trace[i];}
 start_trace();reference_mesh(mode,a,b,c,d);tracing=false;
 check(!trace_overflow&&trace_count==count&&!current->drawing,"all emitted strips match reference count");
 for(unsigned k=0;k<count;++k){check(actual[k].primitive==trace[k].primitive&&actual[k].count==trace[k].count,"every strip topology and vertex count");for(UINT i=0;i<actual[k].count;++i){const auto &x=actual[k].vertices[i],&y=trace[k].vertices[i];for(unsigned n=0;n<4;++n)check(x.position[n]==y.position[n]&&x.color[n]==y.color[n]&&x.uv[n]==y.uv[n],"every strip vertex and attribute");}}
}
int main(){
 auto *ctx=new Context(nullptr,1);ctx->list_space=new ListSpace;Drawable unavailable(nullptr,nullptr);ctx->drawable=&unavailable;current=ctx;
 auto point=reinterpret_cast<void(APIENTRY*)(GLint,GLint)>(dispatch().slots[239]);auto mesh=reinterpret_cast<void(APIENTRY*)(GLenum,GLint,GLint,GLint,GLint)>(dispatch().slots[238]);check(point&&mesh,"ABI239/238");
 const GLdouble cp[]={0,0,0,1,0,0,0,1,0,1,1,0};map2<GLdouble>(GL_MAP2_VERTEX_3,0,1,3,2,0,1,6,2,cp);ctx->maps2[7].enabled=true;map_grid2d(2,0,1,2,0,1);
 point(-1,3);check(ctx->error==GL_INVALID_OPERATION&&ctx->vertex_count==0,"point requires caller primitive with enabled vertex map");ctx->error=GL_NO_ERROR;
 begin(GL_POINTS);point(-1,3);check(ctx->vertex_count==1&&ctx->vertices[0].position[0]==-.5f&&ctx->vertices[0].position[1]==1.5f,"point extrapolates both grid indices");end();
 for(GLenum mode:{GL_POINT,GL_LINE,GL_FILL})for(auto range:{std::array<GLint,4>{0,1,0,1},{-1,2,-1,2},{2,2,0,1},{1,0,0,1},{0,1,1,0},{INT_MAX,INT_MAX,INT_MAX,INT_MAX}})compare_mesh(mode,range[0],range[1],range[2],range[3]);
 ctx->error=GL_NO_ERROR;mesh(GL_LINE_LOOP,0,1,0,1);check(ctx->error==GL_INVALID_ENUM,"invalid mesh mode");ctx->error=GL_NO_ERROR;begin(GL_POINTS);const auto count=ctx->vertex_count;mesh(GL_POINT,0,1,0,1);check(ctx->error==GL_INVALID_OPERATION&&ctx->drawing&&ctx->vertex_count==count,"mesh rejects nested Begin without mutation");end();ctx->error=GL_NO_ERROR;
 color4f(.2f,.4f,.6f,1);GLfloat saved_color[4];std::copy_n(ctx->vertex_color,4,saved_color);const auto saved_normal=ctx->normal;
 new_list(0xf00000eeu,GL_COMPILE);mesh(GL_LINE,-1,1,-1,1);end_list();auto *list=*find_list(0xf00000eeu);check(list&&list->count==1&&list->commands[0].op==ListOp::eval_mesh2,"semantic mesh command captured once");map_grid2d(4,2,6,4,-2,2);
 start_trace();call_list(0xf00000eeu);tracing=false;check(trace_count==6&&trace[0].vertices[0].position[0]==1&&trace[0].vertices[0].position[1]==-3&&!ctx->drawing,"mesh replay uses current grid across all row and column strips");
 check(!std::memcmp(saved_color,ctx->vertex_color,sizeof(saved_color))&&!std::memcmp(&saved_normal,&ctx->normal,sizeof(saved_normal)),"current attributes preserved");ctx->error=GL_NO_ERROR;
 new_list(0xf00000efu,GL_COMPILE_AND_EXECUTE);mesh(GL_POINT,0,1,0,1);end_list();list=*find_list(0xf00000efu);check(list&&list->count==1&&!ctx->compiling&&ctx->vertex_count==4,"mesh compile execute preserves full high list id");ctx->error=GL_NO_ERROR;
 new_list(0xf00000f0u,GL_COMPILE_AND_EXECUTE);begin(GL_POINTS);point(0,0);end();end_list();list=*find_list(0xf00000f0u);check(list&&list->count==3&&list->commands[1].op==ListOp::eval_point2&&ctx->vertex_count==1&&!ctx->compiling,"point semantic list within caller Begin");ctx->error=GL_NO_ERROR;
 map_grid2d(INT_MAX,1,std::nextafter(1.0,2.0),INT_MAX,-3,5);begin(GL_POINTS);point(INT_MAX,INT_MAX);check(ctx->vertex_count==1&&ctx->vertices[0].position[0]==1&&ctx->vertices[0].position[1]==5,"INT_MAX exact endpoints");end();
 ctx->maps2[7].enabled=false;start_trace();mesh(GL_POINT,0,1,0,1);tracing=false;check(!trace_count,"disabled vertex maps emit no primitive");
 current=nullptr;delete ctx;std::puts("PASS EvalPoint2/EvalMesh2 every-strip CPU trace, grid extrapolation, QUAD_STRIP fill, semantic lists and state; backend pixels remain open");
}
