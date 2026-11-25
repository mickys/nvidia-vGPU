#include <cstdio>
#include <cstdlib>
#include "../src/um/osvgpu_gl_icd.cpp"
static unsigned checks;
static void check(bool v,const char *why){++checks;if(!v){std::fprintf(stderr,"FAIL %s GL=0x%x\n",why,current?current->error:0);std::exit(3);}}
using Viewport=void(APIENTRY*)(GLint,GLint,GLsizei,GLsizei);
static void view(GLint x,GLint y,GLsizei w,GLsizei h){reinterpret_cast<Viewport>(dispatch().slots[305])(x,y,w,h);check(get_error()==GL_NO_ERROR,"viewport call");}
static void verify(GLint x,GLint y,GLint w,GLint h){GLint v[6]={7,0,0,0,0,9};get_state<GLint>(GL_VIEWPORT,v+1);check(get_error()==GL_NO_ERROR&&v[0]==7&&v[5]==9,"viewport query bounds");check(v[1]==x&&v[2]==y&&v[3]==w&&v[4]==h,"viewport origin and extent");}
static void depth(double n,double f){GLdouble v[2]={};get_state<GLdouble>(GL_DEPTH_RANGE,v);check(v[0]==n&&v[1]==f,"depth range group");}
static void transform_state(GLenum mode,bool normalize){GLint m=0;get_state<GLint>(GL_MATRIX_MODE,&m);check(m==GLint(mode)&&bool(is_enabled(GL_NORMALIZE))==normalize,"transform mode and normalization");}
static void polygon_state(GLenum face,GLenum front,bool enabled){GLint f=0,w=0;get_state<GLint>(GL_CULL_FACE_MODE,&f);get_state<GLint>(GL_FRONT_FACE,&w);check(f==GLint(face)&&w==GLint(front)&&bool(is_enabled(GL_CULL_FACE))==enabled,"polygon cull and winding state");}
int main(){auto *ctx=new Context(nullptr,1);ctx->list_space=new ListSpace;current=ctx;
 view(-3,7,31,19);depth_range(.25,.75);push_attrib(GL_VIEWPORT_BIT);view(0,0,8,9);depth_range(0,1);pop_attrib();verify(-3,7,31,19);depth(.25,.75);
 matrix_mode(GL_PROJECTION);set_capability<true>(GL_NORMALIZE);push_attrib(GL_TRANSFORM_BIT);matrix_mode(GL_TEXTURE);set_capability<false>(GL_NORMALIZE);const GLfloat scalevalues[16]={2,0,0,0,0,3,0,0,0,0,4,0,0,0,0,1};load_matrix(scalevalues);pop_attrib();transform_state(GL_PROJECTION,true);check(ctx->texture_matrix.top.values[0]==2&&ctx->texture_matrix.top.values[5]==3,"attribute pop must not restore matrix contents");
 set_capability<true>(GL_CULL_FACE);cull_face(GL_FRONT);front_face(GL_CW);push_attrib(GL_POLYGON_BIT);set_capability<false>(GL_CULL_FACE);cull_face(GL_BACK);front_face(GL_CCW);pop_attrib();polygon_state(GL_FRONT,GL_CW,true);
 for(auto mask:{GL_CURRENT_BIT,GL_COLOR_BUFFER_BIT,GL_PIXEL_MODE_BIT,GL_SCISSOR_BIT}){push_attrib(mask);view(2,4,12,14);matrix_mode(GL_MODELVIEW);set_capability<false>(GL_NORMALIZE);cull_face(GL_BACK);front_face(GL_CCW);set_capability<false>(GL_CULL_FACE);pop_attrib();verify(2,4,12,14);transform_state(GL_MODELVIEW,false);polygon_state(GL_BACK,GL_CCW,false);}
 view(1,2,20,22);matrix_mode(GL_PROJECTION);set_capability<true>(GL_NORMALIZE);set_capability<true>(GL_CULL_FACE);cull_face(GL_FRONT);front_face(GL_CW);push_attrib(GL_ALL_ATTRIB_BITS);view(3,4,30,32);matrix_mode(GL_TEXTURE);set_capability<false>(GL_NORMALIZE);set_capability<false>(GL_CULL_FACE);cull_face(GL_BACK);front_face(GL_CCW);pop_attrib();verify(1,2,20,22);transform_state(GL_PROJECTION,true);polygon_state(GL_FRONT,GL_CW,true);
 push_attrib(GL_VIEWPORT_BIT);view(3,4,30,32);push_attrib(GL_VIEWPORT_BIT);view(5,6,40,42);pop_attrib();verify(3,4,30,32);pop_attrib();verify(1,2,20,22);
 new_list(501,GL_COMPILE);view(-9,11,33,35);end_list();verify(1,2,20,22);call_list(501);verify(-9,11,33,35);
 new_list(502,GL_COMPILE_AND_EXECUTE);view(17,-19,43,45);end_list();verify(17,-19,43,45);view(1,2,20,22);call_list(502);verify(17,-19,43,45);
 new_list(503,GL_COMPILE);push_attrib(GL_VIEWPORT_BIT|GL_TRANSFORM_BIT|GL_POLYGON_BIT);view(1,1,1,1);matrix_mode(GL_TEXTURE);set_capability<false>(GL_NORMALIZE);set_capability<false>(GL_CULL_FACE);pop_attrib();end_list();call_list(503);verify(17,-19,43,45);transform_state(GL_PROJECTION,true);polygon_state(GL_FRONT,GL_CW,true);
 view(INT_MIN,INT_MAX,max_viewport+1,max_viewport+1);verify(INT_MIN,INT_MAX,max_viewport,max_viewport);new_list(504,GL_COMPILE);view(INT_MIN,INT_MAX,0,0);end_list();call_list(504);verify(INT_MIN,INT_MAX,0,0);
 reinterpret_cast<Viewport>(dispatch().slots[305])(0,0,-1,2);check(get_error()==GL_INVALID_VALUE,"negative viewport dimensions");verify(INT_MIN,INT_MAX,0,0);
 // Observe restored viewport/depth through production raster-position transformation.
 Drawable drawable(nullptr,nullptr);drawable.width=64;drawable.height=64;ctx->drawable=&drawable;ctx->selection.mode=GL_FEEDBACK;matrix_mode(GL_MODELVIEW);load_identity();matrix_mode(GL_PROJECTION);load_identity();matrix_mode(GL_TEXTURE);load_identity();view(4,6,32,16);depth_range(.25,.75);push_attrib(GL_VIEWPORT_BIT);view(0,0,2,2);depth_range(0,1);pop_attrib();raster_position(0,0,0,1);check(ctx->raster_position.valid&&ctx->raster_position.window[0]==20&&ctx->raster_position.window[1]==14&&ctx->raster_position.window[2]==.5,"restored viewport and depth consumed by raster transform");ctx->selection.mode=GL_RENDER;
 ctx->drawing=true;reinterpret_cast<Viewport>(dispatch().slots[305])(0,0,1,1);check(get_error()==GL_INVALID_OPERATION,"viewport inside Begin/End");ctx->drawing=false;verify(4,6,32,16);
 ctx->drawable=nullptr;current=nullptr;delete ctx;std::printf("PASS attribute/viewport: %u checks; viewport/transform/polygon restore, mask isolation, lists, bounds and raster consumer; CPU/Wine only\n",checks);
}
