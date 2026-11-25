#include <cstdio>
#include <cstdlib>
#include "../src/um/osvgpu_gl_icd.cpp"
static unsigned checks;
static void check(bool value,const char *why){++checks;if(!value){std::fprintf(stderr,"FAIL %s GL=0x%x\n",why,current?current->error:0);std::exit(3);}}
constexpr GLenum targets[]={GL_FOG_HINT,GL_PERSPECTIVE_CORRECTION_HINT,GL_POINT_SMOOTH_HINT,GL_LINE_SMOOTH_HINT,GL_POLYGON_SMOOTH_HINT};
using Hint=void(APIENTRY*)(GLenum,GLenum);
template<class T>using Query=void(APIENTRY*)(GLenum,T*);
static Hint set_hint(){return reinterpret_cast<Hint>(dispatch().slots[158]);}
template<class T>static void query(unsigned slot,GLenum name,GLenum expected){T out[2]={T(0),T(7)};reinterpret_cast<Query<T>>(dispatch().slots[slot])(name,out);check(get_error()==GL_NO_ERROR,"typed query accepted");check(out[0]==T(std::is_same_v<T,GLboolean>?GL_TRUE:expected),"typed hint mode");check(out[1]==T(7),"one-value query guard");}
static void verify(GLenum mode){for(auto target:targets){query<GLboolean>(258,target,mode);query<GLdouble>(260,target,mode);query<GLfloat>(262,target,mode);query<GLint>(263,target,mode);}}
static void all(GLenum mode){for(auto target:targets){set_hint()(target,mode);check(get_error()==GL_NO_ERROR,"all five hint targets accepted");}}
int main(){auto *ctx=new Context(nullptr,1);ctx->list_space=new ListSpace;current=ctx;verify(GL_DONT_CARE);
 for(auto mode:{GL_FASTEST,GL_NICEST,GL_DONT_CARE}){all(mode);verify(mode);}
 all(GL_FASTEST);push_attrib(GL_HINT_BIT);all(GL_NICEST);pop_attrib();verify(GL_FASTEST);
 push_attrib(GL_ALL_ATTRIB_BITS);all(GL_DONT_CARE);pop_attrib();verify(GL_FASTEST);
 push_attrib(GL_HINT_BIT);all(GL_NICEST);push_attrib(GL_HINT_BIT);all(GL_DONT_CARE);pop_attrib();verify(GL_NICEST);pop_attrib();verify(GL_FASTEST);
 for(auto mask:{GL_FOG_BIT,GL_POINT_BIT,GL_LINE_BIT,GL_POLYGON_BIT,GL_ENABLE_BIT,GL_CURRENT_BIT}){all(GL_FASTEST);push_attrib(mask);all(GL_NICEST);pop_attrib();verify(GL_NICEST);}
 all(GL_FASTEST);new_list(301,GL_COMPILE);all(GL_NICEST);end_list();verify(GL_FASTEST);call_list(301);verify(GL_NICEST);
 new_list(302,GL_COMPILE_AND_EXECUTE);all(GL_DONT_CARE);end_list();verify(GL_DONT_CARE);all(GL_FASTEST);call_list(302);verify(GL_DONT_CARE);
 new_list(303,GL_COMPILE);push_attrib(GL_HINT_BIT);all(GL_NICEST);pop_attrib();end_list();all(GL_FASTEST);call_list(303);verify(GL_FASTEST);
 for(auto target:targets){set_hint()(target,0xdead);check(get_error()==GL_INVALID_ENUM,"invalid mode rejected");}verify(GL_FASTEST);
 for(auto target:{GLenum(0xdead),GLenum(0x8192),GLenum(0x84ef)}){set_hint()(target,GL_NICEST);check(get_error()==GL_INVALID_ENUM,"invalid or later-version target rejected");}verify(GL_FASTEST);
 ctx->drawing=true;for(auto target:targets){set_hint()(target,GL_NICEST);check(get_error()==GL_INVALID_OPERATION,"hint forbidden within Begin/End");}ctx->drawing=false;verify(GL_FASTEST);
 all(GL_DONT_CARE);for(unsigned i=0;i<max_attrib_depth;++i)push_attrib(GL_HINT_BIT);push_attrib(GL_HINT_BIT);check(get_error()==GL_STACK_OVERFLOW,"hint stack overflow");all(GL_NICEST);for(unsigned i=0;i<max_attrib_depth;++i)pop_attrib();verify(GL_DONT_CARE);pop_attrib();check(get_error()==GL_STACK_UNDERFLOW,"hint stack underflow");
 current=nullptr;delete ctx;std::printf("PASS GL1.1 hints: %u checks, five targets/three modes/four queries, attribute groups and lists; advisory state only, no smoothing claim\n",checks);
}
