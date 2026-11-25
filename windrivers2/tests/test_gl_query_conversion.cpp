#include <cstdio>
#include <cstdlib>
#include "../src/um/osvgpu_gl_icd.cpp"
static unsigned checks;
static void check(bool value,const char *why){++checks;if(!value){std::fprintf(stderr,"FAIL %s GL=0x%x\n",why,current?current->error:0);std::exit(3);}}
template<class T>using Query=void(APIENTRY*)(GLenum,T*);
template<class T>static void query(unsigned slot,GLenum name,const double *expected,unsigned count,bool normalized=false){T out[18];std::fill_n(out,18,T(7));reinterpret_cast<Query<T>>(dispatch().slots[slot])(name,out+1);check(get_error()==GL_NO_ERROR,"legal typed query");check(out[0]==T(7)&&out[count+1]==T(7),"query bounds");for(unsigned i=0;i<count;++i){double want=expected[i];if constexpr(std::is_same_v<T,GLboolean>)want=want!=0;else if constexpr(std::is_same_v<T,GLint>)want=normalized?signed_color_query(GLfloat(want)):std::round(want);check(double(out[i+1])==double(T(want)),"typed value conversion");}}
static void all(GLenum name,const double *values,unsigned count,bool normalized=false){query<GLboolean>(258,name,values,count,normalized);query<GLdouble>(260,name,values,count,normalized);query<GLfloat>(262,name,values,count,normalized);query<GLint>(263,name,values,count,normalized);}
int main(){auto *ctx=new Context(nullptr,1);ctx->list_space=new ListSpace;current=ctx;
 const double data[16]={0,.25,-.75,1.25,-1.75,2.25,-2.75,3.25,-3.75,4.25,-4.75,5.25,-5.75,6.25,-6.75,1};
 const double identity[16]={1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1};
 for(auto mode:{GL_MODELVIEW,GL_PROJECTION,GL_TEXTURE}){matrix_mode(mode);const GLenum pname=mode==GL_MODELVIEW?GL_MODELVIEW_MATRIX:mode==GL_PROJECTION?GL_PROJECTION_MATRIX:GL_TEXTURE_MATRIX;all(pname,identity,16);load_matrix(data);all(pname,data,16);push_matrix();load_identity();all(pname,identity,16);pop_matrix();all(pname,data,16);}
 for(auto mode:{GL_MODELVIEW,GL_PROJECTION,GL_TEXTURE}){matrix_mode(mode);load_identity();}matrix_mode(GL_MODELVIEW);
 new_list(401,GL_COMPILE);load_matrix(data);double during[16]={};get_state<GLdouble>(GL_MODELVIEW_MATRIX,during);check(during[0]==1&&during[1]==0,"query executes during list compile");end_list();all(GL_MODELVIEW_MATRIX,identity,16);call_list(401);all(GL_MODELVIEW_MATRIX,data,16);
 const GLenum scalar_names[]={GL_ZOOM_X,GL_ZOOM_Y,GL_RED_SCALE,GL_GREEN_SCALE,GL_BLUE_SCALE,GL_ALPHA_SCALE,GL_RED_BIAS,GL_GREEN_BIAS,GL_BLUE_BIAS,GL_ALPHA_BIAS,GL_DEPTH_SCALE,GL_DEPTH_BIAS,GL_POINT_SIZE,GL_FOG_START,GL_FOG_END,GL_FOG_DENSITY};
 for(auto name:scalar_names){if(name==GL_ZOOM_X||name==GL_ZOOM_Y)pixel_zoom(.75f,.75f);else if(name==GL_POINT_SIZE)point_size(.75f);else if(name==GL_FOG_START||name==GL_FOG_END||name==GL_FOG_DENSITY){GLfloat v=.75f;set_fog(name,&v);}else pixel_transfer_f(name,.75f);const double expected[]={.75};all(name,expected,1);}
 pixel_zoom(-.75f,-2.75f);const double x[]={-.75},y[]={-2.75};all(GL_ZOOM_X,x,1);all(GL_ZOOM_Y,y,1);
 const double color[]={1,-1,.25,-.75};color4f(1,-1,.25f,-.75f);all(GL_CURRENT_COLOR,color,4,true);
 const double clear[]={0,.25,.75,1};clear_color(0,.25f,.75f,1);all(GL_COLOR_CLEAR_VALUE,clear,4,true);
 ctx->normal={1,-1,.25f};const double normal[]={1,-1,.25};all(GL_CURRENT_NORMAL,normal,3,true);
 GLint out[2]={17,19};get_state<GLint>(0xdead,out);check(get_error()==GL_INVALID_ENUM&&out[0]==17&&out[1]==19,"invalid pname leaves buffer untouched");ctx->drawing=true;get_state<GLint>(GL_MODELVIEW_MATRIX,out);check(get_error()==GL_INVALID_OPERATION&&out[0]==17,"matrix query forbidden in Begin/End");ctx->drawing=false;
 current=nullptr;delete ctx;std::printf("PASS query conversion: %u checks, three matrices/four typed queries, float scalar round and normalized color/normal paths; CPU state only\n",checks);
}
