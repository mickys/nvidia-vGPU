#include <cstdio>
#include <cstdlib>
#include <climits>
#include "../src/um/osvgpu_gl_icd.cpp"
static void check(bool b,const char *why){if(!b){std::fprintf(stderr,"FAIL %s\n",why);std::exit(1);}}
using Pointer=void(APIENTRY*)(GLenum,GLsizei,const GLvoid*);
template<typename T> void values(Pointer pointer,GLenum type,T second){
 GLubyte data[64];std::fill_n(data,64,0xa5);const T first=T(3);const int pitch=sizeof(T)+3;
 memcpy(data+1,&first,sizeof(T));memcpy(data+1+pitch,&second,sizeof(T));GLubyte before[64];memcpy(before,data,64);
 pointer(type,pitch,data+1);set_client_state<true>(GL_INDEX_ARRAY);array_element(1);
 check(current->error==GL_NO_ERROR&&current->color_index==static_cast<GLfloat>(second),"unaligned strided direct index conversion");
 check(!memcmp(before,data,64),"input guard bytes unchanged");
 GLint query[2]={-9,-9};get_state(GL_INDEX_ARRAY_TYPE,query);check(query[0]==static_cast<GLint>(type)&&query[1]==-9,"type query arity");
 get_state(GL_INDEX_ARRAY_STRIDE,query);check(query[0]==pitch,"specified stride query");
 T packed[2]={first,second};pointer(type,0,packed);array_element(1);get_state(GL_INDEX_ARRAY_STRIDE,query);
 check(query[0]==0&&current->color_index==static_cast<GLfloat>(second),"zero stride uses scalar width but queries zero");
}
int main(){
 auto *ctx=new Context(nullptr,1);ctx->list_space=new ListSpace;current=ctx;
 Pointer pointer=reinterpret_cast<Pointer>(dispatch().slots[314]);GLint value=-9;GLvoid *address=reinterpret_cast<void*>(1);
 get_state(GL_INDEX_ARRAY_TYPE,&value);check(value==GL_FLOAT,"initial type");get_state(GL_INDEX_ARRAY_STRIDE,&value);check(value==0,"initial stride");get_pointerv(GL_INDEX_ARRAY_POINTER,&address);check(!address&&!is_enabled(GL_INDEX_ARRAY),"initial pointer and enable");
 values<GLubyte>(pointer,GL_UNSIGNED_BYTE,231);values<GLshort>(pointer,GL_SHORT,-1234);values<GLint>(pointer,GL_INT,INT_MIN);values<GLfloat>(pointer,GL_FLOAT,2.25f);values<GLdouble>(pointer,GL_DOUBLE,-0.625);
 GLint a[2]={11,-17},b[2]={23,29};pointer(GL_INT,0,a);set_client_state<true>(GL_INDEX_ARRAY);
 push_client_attrib(GL_CLIENT_VERTEX_ARRAY_BIT);pointer(GL_INT,8,b);set_client_state<false>(GL_INDEX_ARRAY);pop_client_attrib();get_pointerv(GL_INDEX_ARRAY_POINTER,&address);get_state(GL_INDEX_ARRAY_STRIDE,&value);check(address==a&&value==0&&is_enabled(GL_INDEX_ARRAY),"client attrib restores pointer type stride enable");
 push_attrib(GL_ALL_ATTRIB_BITS);pointer(GL_INT,0,b);pop_attrib();get_pointerv(GL_INDEX_ARRAY_POINTER,&address);check(address==b,"server attrib does not restore client pointer");
 index_scalar(13);new_list(7,GL_COMPILE);pointer(GL_INT,0,a);array_element(1);end_list();check(ctx->color_index==13,"array element compile deferred");
 a[1]=999;pointer(GL_INT,0,b);call_list(7);get_pointerv(GL_INDEX_ARRAY_POINTER,&address);check(ctx->color_index==-17&&address==b,"list owns scalar value and does not capture pointer setter");
 new_list(8,GL_COMPILE_AND_EXECUTE);array_element(1);end_list();check(ctx->color_index==29,"compile execute index array");b[1]=901;call_list(8);check(ctx->color_index==29,"compile execute captured value");
 GLfloat positions[4]={0,0,1,1};a[1]=-37;pointer(GL_INT,0,a);array_pointer<array_vertex>(2,GL_FLOAT,0,positions);set_client_state<true>(GL_VERTEX_ARRAY);
 new_list(9,GL_COMPILE);draw_arrays(GL_POINTS,0,2);end_list();auto *list=*find_list(9);check(list&&list->count==1&&list->commands[0].array_vertices&&list->commands[0].array_vertices[1].color_index==-37,"DrawArrays list owns index attributes");
 a[1]=100;check(list->commands[0].array_vertices[1].color_index==-37,"draw snapshot independent of client mutation");set_client_state<false>(GL_VERTEX_ARRAY);
 pointer(GL_INT,0,b);const auto base=ctx->arrays.index_array.base;pointer(GL_UNSIGNED_SHORT,0,a);check(ctx->error==GL_INVALID_ENUM&&ctx->arrays.index_array.base==base,"invalid type atomic");ctx->error=GL_NO_ERROR;
 pointer(GL_INT,-1,a);check(ctx->error==GL_INVALID_VALUE&&ctx->arrays.index_array.base==base,"negative stride atomic");ctx->error=GL_NO_ERROR;
 ctx->drawing=true;pointer(GL_INT,0,a);check(ctx->error==GL_INVALID_OPERATION&&ctx->arrays.index_array.base==base,"BeginEnd pointer guard");ctx->drawing=false;ctx->error=GL_NO_ERROR;
 const GLfloat prior=ctx->color_index;pointer(GL_DOUBLE,0,reinterpret_cast<void*>(UINTPTR_MAX-3));array_element(0);check(ctx->error==GL_INVALID_OPERATION&&ctx->color_index==prior,"overflow rejected before read");ctx->error=GL_NO_ERROR;
 pointer(GL_FLOAT,0,nullptr);array_element(0);check(ctx->error==GL_INVALID_OPERATION&&ctx->color_index==prior,"null enabled array guarded");ctx->error=GL_NO_ERROR;get_pointerv(GL_INDEX_ARRAY_POINTER,&address);check(!address,"null pointer legal descriptor");
 GLfloat interleaved[6]={};interleaved_arrays(GL_C3F_V3F,0,interleaved);check(!is_enabled(GL_INDEX_ARRAY),"interleaved arrays disables index array");
 auto *other=new Context(nullptr,1);other->list_space=new ListSpace;current=other;get_pointerv(GL_INDEX_ARRAY_POINTER,&address);check(!address&&!is_enabled(GL_INDEX_ARRAY),"context isolation");current=ctx;
 std::puts("PASS IndexPointer five types, packed and strided values, client state, copied lists, draw snapshots and guards");return 0;
}
