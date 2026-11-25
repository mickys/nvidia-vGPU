#include <cstdio>
#include <cstdlib>
#include <climits>
#include "../src/um/osvgpu_gl_icd.cpp"
static void check(bool ok,const char *why){if(!ok){std::fprintf(stderr,"FAIL %s\n",why);std::exit(1);}}
template<typename T> static void pair(unsigned scalar,unsigned vector,T value){
 const auto &slots=dispatch().slots;
 reinterpret_cast<void(APIENTRY*)(T)>(slots[scalar])(value);
 GLfloat f[2]={-99,-99};get_state(GL_CURRENT_INDEX,f);
 check(f[0]==static_cast<GLfloat>(value)&&f[1]==-99,"scalar exact conversion and query arity");
 T input=value;reinterpret_cast<void(APIENTRY*)(const T*)>(slots[vector])(&input);
 input=T(0);get_state(GL_CURRENT_INDEX,f);check(f[0]==static_cast<GLfloat>(value),"vector copied input");
}
int main(){
 auto *a=new Context(nullptr,1);a->list_space=new ListSpace;current=a;
 GLfloat f[2]={-9,-9};get_state(GL_CURRENT_INDEX,f);check(f[0]==1&&f[1]==-9,"initial index");
 pair<GLdouble>(44,45,-17.75);pair<GLfloat>(46,47,1024.25f);pair<GLint>(48,49,INT_MIN);pair<GLshort>(50,51,SHRT_MIN);pair<GLubyte>(315,316,255);
 a->drawing=true;index_scalar(GLshort(-23));check(a->color_index==-23&&a->error==GL_NO_ERROR,"legal inside BeginEnd");a->drawing=false;
 GLint i[2]={-9,-9};index_scalar(2.6f);get_state(GL_CURRENT_INDEX,i);check(i[0]==3&&i[1]==-9,"rounded integer query");
 GLboolean b[2]={9,9};index_scalar(0);get_state(GL_CURRENT_INDEX,b);check(b[0]==GL_FALSE&&b[1]==9,"boolean zero");index_scalar(-4);get_state(GL_CURRENT_INDEX,b);check(b[0]==GL_TRUE,"boolean nonzero");
 const GLfloat red=a->vertex_color[0];index_scalar(13);check(a->vertex_color[0]==red,"RGBA color unchanged");
 push_attrib(GL_CURRENT_BIT);index_scalar(-100);pop_attrib();check(a->color_index==13,"current bit restore");
 push_attrib(GL_ALL_ATTRIB_BITS);index_scalar(21);pop_attrib();check(a->color_index==13,"all attrib restore");
 push_attrib(GL_LIGHTING_BIT);index_scalar(17);pop_attrib();check(a->color_index==17,"unrelated group does not restore index");
 GLdouble v=9.125;new_list(1,GL_COMPILE);index_vector(&v);end_list();v=800;check(a->color_index==17,"compile defers");call_list(1);check(a->color_index==9.125f,"list owns vector value");
 new_list(2,GL_COMPILE_AND_EXECUTE);index_scalar(GLubyte(254));end_list();check(a->color_index==254,"compile execute");index_scalar(-1);call_list(2);check(a->color_index==254,"replay execute");
 index_vector<GLfloat>(nullptr);check(a->error==GL_INVALID_VALUE&&a->color_index==254,"null guard unchanged");a->error=GL_NO_ERROR;
 get_state(GL_CURRENT_RASTER_INDEX,f);check(f[0]==1,"RGBA raster index remains initial");
 auto *other=new Context(nullptr,1);other->list_space=new ListSpace;current=other;get_state(GL_CURRENT_INDEX,f);check(f[0]==1,"context default isolation");index_scalar(-7);current=a;check(a->color_index==254,"context state isolation");
 std::puts("PASS ten index setter ordinals, numeric conversion, queries, BeginEnd, copied lists, attribute groups and context isolation");return 0;
}
