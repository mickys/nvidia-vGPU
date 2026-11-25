#include <cstdio>
#include <cstdlib>
#include "../src/um/osvgpu_gl_icd.cpp"
static void check(bool ok, const char *why) { if (!ok) { std::fprintf(stderr,"%s\n",why); std::exit(1); } }
int main() {
 auto *ctx=new Context(nullptr,1); ctx->list_space=new ListSpace; current=ctx;
 auto pointer=reinterpret_cast<void(APIENTRY*)(GLsizei,const GLvoid*)>(dispatch().slots[312]);
 auto element=reinterpret_cast<void(APIENTRY*)(GLint)>(dispatch().slots[306]);
 auto arrays=reinterpret_cast<void(APIENTRY*)(GLenum,GLint,GLsizei)>(dispatch().slots[310]);
 auto elements=reinterpret_cast<void(APIENTRY*)(GLenum,GLsizei,GLenum,const GLvoid*)>(dispatch().slots[311]);
 GLint stride=-1; GLvoid *queried=reinterpret_cast<void*>(1);
 get_state(GL_EDGE_FLAG_ARRAY_STRIDE,&stride); get_pointerv(GL_EDGE_FLAG_ARRAY_POINTER,&queried);
 check(stride==0 && queried==nullptr && !is_enabled(GL_EDGE_FLAG_ARRAY) && ctx->error==GL_NO_ERROR,"default edge array state");
 GLboolean flags[]={1,99,0,99,7,99}; pointer(2,flags); set_client_state<true>(GL_EDGE_FLAG_ARRAY);
 get_state(GL_EDGE_FLAG_ARRAY_STRIDE,&stride);get_pointerv(GL_EDGE_FLAG_ARRAY_POINTER,&queried);check(stride==2 && queried==flags && is_enabled(GL_EDGE_FLAG_ARRAY),"stride pointer enable queries");
 element(0);check(ctx->edge,"nonzero flag true");element(1);check(!ctx->edge,"strided false");element(2);check(ctx->edge,"noncanonical boolean true");
 GLboolean packed[12]={0,1,0};pointer(0,packed);element(0);check(!ctx->edge,"packed first byte");element(1);check(ctx->edge,"packed one-byte stride");element(2);check(!ctx->edge,"packed third byte");pointer(2,flags);
 set_client_state<false>(GL_EDGE_FLAG_ARRAY);ctx->edge=false;element(0);check(!ctx->edge,"disabled array retains current edge");set_client_state<true>(GL_EDGE_FLAG_ARRAY);
 pointer(-1,nullptr);check(ctx->error==GL_INVALID_VALUE && ctx->arrays.edge.base==reinterpret_cast<uintptr_t>(flags),"negative stride preserves descriptor");ctx->error=GL_NO_ERROR;
 push_client_attrib(GL_CLIENT_VERTEX_ARRAY_BIT);pointer(0,nullptr);set_client_state<false>(GL_EDGE_FLAG_ARRAY);pop_client_attrib();get_pointerv(GL_EDGE_FLAG_ARRAY_POINTER,&queried);check(queried==flags && is_enabled(GL_EDGE_FLAG_ARRAY),"client attrib restores pointer and enable");
 const GLfloat vertices[3][3]={{0,0,0},{.5f,0,0},{0,.5f,0}};array_pointer<array_vertex>(3,GL_FLOAT,0,vertices);set_client_state<true>(GL_VERTEX_ARRAY);
 begin(GL_TRIANGLES);for(int i=0;i<3;++i)element(i);ctx->drawing=false;
 check(ctx->edges[0] && !ctx->edges[1] && ctx->edges[2],"ArrayElement captured per-vertex flags");
 ctx->polygon_mode[0]=ctx->polygon_mode[1]=GL_LINE;unsigned boundary_vertices=0;
 check(emit_polygon_boundaries(GL_TRIANGLES,GL_LINE,[&](const Vertex&,const Vertex&,UINT,bool){boundary_vertices+=2;}),"production boundary assembly");check(boundary_vertices==4,"only two flagged edges emitted");ctx->polygon_mode[0]=ctx->polygon_mode[1]=GL_FILL;
 ctx->edge=false;arrays(GL_TRIANGLES,0,2);check(ctx->edges[0] && !ctx->edges[1] && !ctx->edge && ctx->error==GL_NO_ERROR,"DrawArrays reads flags and preserves unspecified current state");
 const GLubyte indices[2]={1,0};elements(GL_TRIANGLES,2,GL_UNSIGNED_BYTE,indices);check(!ctx->edges[0] && ctx->edges[1] && !ctx->edge && ctx->error==GL_NO_ERROR,"DrawElements remaps edge flags");
 new_list(9,GL_COMPILE);arrays(GL_TRIANGLES,0,3);end_list();flags[0]=flags[4]=0;set_client_state<false>(GL_EDGE_FLAG_ARRAY);ctx->cull=true;ctx->cull_face=GL_FRONT_AND_BACK;call_list(9);check(ctx->edges[0] && !ctx->edges[1] && ctx->edges[2],"compiled array flags copied independent of client memory and enables");ctx->cull=false;
 new_list(10,GL_COMPILE);pointer(0,flags);end_list();check(ctx->arrays.edge.specified_stride==0 && ctx->arrays.edge.stride==1,"pointer executes immediately during list compilation");pointer(2,flags);call_list(10);check(ctx->arrays.edge.specified_stride==2,"pointer not retained in list");
 GLfloat interleaved[18]={};set_client_state<true>(GL_EDGE_FLAG_ARRAY);interleaved_arrays(GL_C3F_V3F,0,interleaved);get_pointerv(GL_EDGE_FLAG_ARRAY_POINTER,&queried);check(!is_enabled(GL_EDGE_FLAG_ARRAY) && queried==flags,"interleaved arrays disable edge flags without changing pointer");
 pointer(1,reinterpret_cast<void*>(UINTPTR_MAX));set_client_state<true>(GL_EDGE_FLAG_ARRAY);element(1);check(ctx->error==GL_INVALID_OPERATION,"overflow rejected before memory read");ctx->error=GL_NO_ERROR;pointer(0,flags);
 current=nullptr;delete ctx;std::puts("edge array ordinal and boundary tests passed");
}
