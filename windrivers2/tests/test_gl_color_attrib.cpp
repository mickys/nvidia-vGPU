#include <cstdio>
#include <cstdlib>
#include "../src/um/osvgpu_gl_icd.cpp"
static void check(bool v,const char *why){if(!v){std::fprintf(stderr,"FAIL %s GL=0x%x\n",why,current?current->error:0);std::exit(1);}}
static void color(GLfloat r,GLfloat g,GLfloat b,GLfloat a){GLfloat v[6]={0,0,0,0,17,19};get_state<GLfloat>(GL_COLOR_CLEAR_VALUE,v);check(v[0]==r&&v[1]==g&&v[2]==b&&v[3]==a,"RGBA clear state restored exactly");check(v[4]==17&&v[5]==19,"clear query remains four components");}
static void blend_state(bool enabled,GLenum src,GLenum dst){GLboolean b=2;GLint s=0,d=0;get_state<GLboolean>(GL_BLEND,&b);get_state<GLint>(GL_BLEND_SRC,&s);get_state<GLint>(GL_BLEND_DST,&d);check(b==(enabled?GL_TRUE:GL_FALSE)&&s==GLint(src)&&d==GLint(dst),"blend enable and factors restored together");}
int main(){
 auto *ctx=new Context(nullptr,1);ctx->list_space=new ListSpace;current=ctx;
 clear_color(-1,2,.25f,.5f);set_capability<true>(GL_BLEND);blend_func(GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA);
 push_attrib(GL_COLOR_BUFFER_BIT);clear_color(.75f,.5f,.125f,1);set_capability<false>(GL_BLEND);blend_func(GL_ONE,GL_ZERO);pop_attrib();
 color(0,1,.25f,.5f);blend_state(true,GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA);
 GLfloat primary[4]={};get_state<GLfloat>(GL_CURRENT_COLOR,primary);check(primary[0]==1&&primary[1]==1&&primary[2]==1&&primary[3]==1,"clear state is independent of current vertex color");
 push_attrib(GL_CURRENT_BIT);clear_color(.125f,.25f,.5f,.75f);set_capability<false>(GL_BLEND);blend_func(GL_ZERO,GL_ONE);pop_attrib();
 color(.125f,.25f,.5f,.75f);blend_state(false,GL_ZERO,GL_ONE);
 push_attrib(GL_COLOR_BUFFER_BIT);clear_color(.75f,.5f,.25f,.125f);push_attrib(GL_CURRENT_BIT);clear_color(1,0,1,0);pop_attrib();color(1,0,1,0);pop_attrib();color(.125f,.25f,.5f,.75f);
 clear_accum(-.5f,.25f,.5f,-.75f);push_attrib(GL_COLOR_BUFFER_BIT);clear_accum(1,1,1,1);clear_color(1,1,1,1);pop_attrib();color(.125f,.25f,.5f,.75f);GLfloat accum[4]={};get_state<GLfloat>(GL_ACCUM_CLEAR_VALUE,accum);check(accum[0]==1&&accum[1]==1&&accum[2]==1&&accum[3]==1,"color group cannot restore accumulation group");
 push_attrib(GL_ALL_ATTRIB_BITS);clear_color(.75f,.125f,.25f,.5f);set_capability<true>(GL_BLEND);blend_func(GL_ONE,GL_ZERO);pop_attrib();color(.125f,.25f,.5f,.75f);blend_state(false,GL_ZERO,GL_ONE);
 new_list(2071,GL_COMPILE);push_attrib(GL_COLOR_BUFFER_BIT);clear_color(.75f,.5f,.25f,.125f);set_capability<true>(GL_BLEND);blend_func(GL_ONE,GL_ZERO);end_list();
 new_list(2072,GL_COMPILE);pop_attrib();end_list();color(.125f,.25f,.5f,.75f);blend_state(false,GL_ZERO,GL_ONE);
 clear_color(.25f,.5f,.75f,1);call_list(2071);color(.75f,.5f,.25f,.125f);blend_state(true,GL_ONE,GL_ZERO);call_list(2072);color(.25f,.5f,.75f,1);blend_state(false,GL_ZERO,GL_ONE);
 GLint depth=-1;get_state<GLint>(GL_ATTRIB_STACK_DEPTH,&depth);check(depth==0,"list attribute stack balanced");
 pop_attrib();check(get_error()==GL_STACK_UNDERFLOW,"underflow error");color(.25f,.5f,.75f,1);blend_state(false,GL_ZERO,GL_ONE);
 ctx->drawing=true;push_attrib(GL_COLOR_BUFFER_BIT);check(get_error()==GL_INVALID_OPERATION,"Begin rejects attribute push");clear_color(0,0,0,0);check(get_error()==GL_INVALID_OPERATION,"Begin rejects clear-color mutation");ctx->drawing=false;color(.25f,.5f,.75f,1);
 for(unsigned i=0;i<max_attrib_depth;++i) { push_attrib(GL_COLOR_BUFFER_BIT); }
 push_attrib(GL_COLOR_BUFFER_BIT);check(get_error()==GL_STACK_OVERFLOW,"full stack rejects extra push");clear_color(0,0,0,0);
 for(unsigned i=0;i<max_attrib_depth;++i) { pop_attrib(); }
 color(.25f,.5f,.75f,1);get_state<GLint>(GL_ATTRIB_STACK_DEPTH,&depth);check(depth==0&&get_error()==GL_NO_ERROR,"maximum-depth stack restores clear state and balances");
 current=nullptr;delete ctx;
 std::puts("PASS color-buffer attributes restore RGBA clear value and blend enable/factors, group isolation, nested/all masks, execution-time lists and bounded error paths. CPU/Wine only.");
}
