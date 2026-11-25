#include <cstdio>
#include <cstdlib>
#include "../src/um/osvgpu_gl_icd.cpp"
static void check(bool b,const char *why){if(!b){std::fprintf(stderr,"FAIL %s\n",why);std::exit(1);}}
int main(){
 auto *a=new Context(nullptr,1);a->list_space=new ListSpace;current=a;
 auto set=reinterpret_cast<void(APIENTRY*)(GLuint)>(dispatch().slots[212]);
 GLint v[2]={7,9};get_state(GL_INDEX_WRITEMASK,v);check(v[0]==-1&&v[1]==9,"initial full mask query arity");
 for(GLuint mask:{0u,1u,0x80000000u,0x12345678u,0xffffffffu}){set(mask);get_state(GL_INDEX_WRITEMASK,v);check(static_cast<GLuint>(v[0])==mask,"all 32 mask bits retained");}
 GLboolean b[2]={9,9};set(0);get_state(GL_INDEX_WRITEMASK,b);check(b[0]==GL_FALSE&&b[1]==9,"boolean zero");set(0x80000000u);get_state(GL_INDEX_WRITEMASK,b);check(b[0]==GL_TRUE,"boolean high bit");
 set(0x12345678u);push_attrib(GL_COLOR_BUFFER_BIT);set(0);pop_attrib();check(a->index_write_mask==0x12345678u,"color buffer restore");
 push_attrib(GL_ALL_ATTRIB_BITS);set(0);pop_attrib();check(a->index_write_mask==0x12345678u,"all attrib restore");
 push_attrib(GL_CURRENT_BIT);set(17);pop_attrib();check(a->index_write_mask==17,"current bit unrelated");
 new_list(1,GL_COMPILE);set(0xa5a5a5a5u);end_list();check(a->index_write_mask==17,"compile deferred");call_list(1);check(a->index_write_mask==0xa5a5a5a5u,"list exact bits");
 new_list(2,GL_COMPILE_AND_EXECUTE);set(0x80000000u);end_list();check(a->index_write_mask==0x80000000u,"compile execute");set(0);call_list(2);check(a->index_write_mask==0x80000000u,"list replay");
 a->drawing=true;set(0);check(a->error==GL_INVALID_OPERATION&&a->index_write_mask==0x80000000u,"BeginEnd rejects without change");a->drawing=false;a->error=GL_NO_ERROR;
 check(a->color_write_mask==15,"RGBA write channels untouched");auto *other=new Context(nullptr,1);other->list_space=new ListSpace;current=other;check(other->index_write_mask==~GLuint(0),"context default");set(0);current=a;check(a->index_write_mask==0x80000000u,"context isolation");
 std::puts("PASS IndexMask ordinal, 32-bit query, lists, attribute groups, BeginEnd and RGBA isolation");return 0;
}
