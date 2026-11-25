#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <climits>
#include "../src/um/osvgpu_gl_icd.cpp"
static void check(bool ok,const char *why){if(!ok){std::fprintf(stderr,"FAIL %s\n",why);std::exit(1);}}
int main(){
 auto *ctx=new Context(nullptr,1);ctx->list_space=new ListSpace;current=ctx;
 auto f=reinterpret_cast<void(APIENTRY*)(GLenum,GLenum,const GLfloat*)>(dispatch().slots[179]);
 auto i=reinterpret_cast<void(APIENTRY*)(GLenum,GLenum,const GLint*)>(dispatch().slots[181]);
 GLfloat got[6]={9,9,9,9,9,9};GLint ints[6]={9,9,9,9,9,9};
 get_tex_parameter_fv(GL_TEXTURE_2D,GL_TEXTURE_BORDER_COLOR,got+1);
 check(got[0]==9&&got[5]==9&&got[1]==0&&got[4]==0,"default and four-component query guards");
 const GLfloat colors[]={.125f,.25f,.5f,1};f(GL_TEXTURE_2D,GL_TEXTURE_BORDER_COLOR,colors);
 get_tex_parameter_fv(GL_TEXTURE_2D,GL_TEXTURE_BORDER_COLOR,got+1);
 check(!std::memcmp(got+1,colors,sizeof(colors))&&ctx->error==GL_NO_ERROR,"float roundtrip");
 get_tex_parameter_iv(GL_TEXTURE_2D,GL_TEXTURE_BORDER_COLOR,ints+1);
 for(unsigned c=0;c<4;++c)check(ints[c+1]==signed_color_query(colors[c]),"signed normalized integer query");
 check(ints[0]==9&&ints[5]==9,"integer output guards");
 const GLint signed_values[]={INT_MIN,0,1,INT_MAX};i(GL_TEXTURE_2D,GL_TEXTURE_BORDER_COLOR,signed_values);
 get_tex_parameter_fv(GL_TEXTURE_2D,GL_TEXTURE_BORDER_COLOR,got+1);
 check(got[1]==0&&got[2]==GLfloat(1.0/4294967295.0)&&got[3]==GLfloat(3.0/4294967295.0)&&got[4]==1,"signed integer input mapping");
 const GLfloat clipped[]={-2,2,.75f,.5f};f(GL_TEXTURE_2D,GL_TEXTURE_BORDER_COLOR,clipped);
 check(ctx->texture().border_color[0]==0&&ctx->texture().border_color[1]==1,"clamped border values");
 bind_texture(GL_TEXTURE_2D,11);check(ctx->texture().border_color[2]==0,"new object defaults");
 f(GL_TEXTURE_2D,GL_TEXTURE_BORDER_COLOR,colors);bind_texture(GL_TEXTURE_2D,12);
 check(ctx->texture().border_color[2]==0,"object isolation");bind_texture(GL_TEXTURE_2D,11);
 check(ctx->texture().border_color[2]==.5f,"object state retained");
 GLfloat captured[]={.2f,.3f,.4f,.5f};new_list(0x80000001u,GL_COMPILE);f(GL_TEXTURE_2D,GL_TEXTURE_BORDER_COLOR,captured);end_list();captured[0]=1;
 check(ctx->texture().border_color[0]==.125f,"compile defers");call_list(0x80000001u);
 check(ctx->texture().border_color[0]==.2f&&(*find_list(0x80000001u))->count==1,"list captures four values");
 new_list(31,GL_COMPILE_AND_EXECUTE);i(GL_TEXTURE_2D,GL_TEXTURE_BORDER_COLOR,signed_values);end_list();
 check(ctx->error==GL_NO_ERROR&&(*find_list(31))->count==1&&ctx->texture().border_color[3]==1,"compile execute");
 const GLint filter[]={GL_NEAREST};i(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,filter);check(ctx->texture().min_filter==GL_NEAREST,"scalar vector delegation");
 f(GL_TEXTURE_2D,GL_TEXTURE_BORDER_COLOR,nullptr);check(ctx->error==GL_INVALID_VALUE,"null vector rejected");ctx->error=GL_NO_ERROR;
 tex_parameter_f(GL_TEXTURE_2D,GL_TEXTURE_BORDER_COLOR,1);check(ctx->error==GL_INVALID_ENUM,"scalar border rejected");ctx->error=GL_NO_ERROR;
 ctx->drawing=true;f(GL_TEXTURE_2D,GL_TEXTURE_BORDER_COLOR,colors);check(ctx->error==GL_INVALID_OPERATION,"inside Begin rejected");ctx->drawing=false;ctx->error=GL_NO_ERROR;
 const GLfloat two_d_border_before_1d=ctx->texture().border_color[2];
 const GLfloat one_d_border[]={.75f,.5f,.25f,1};
 f(GL_TEXTURE_1D,GL_TEXTURE_BORDER_COLOR,one_d_border);
 check(ctx->error==GL_NO_ERROR,"1D border parameter accepted");
 get_tex_parameter_fv(GL_TEXTURE_1D,GL_TEXTURE_BORDER_COLOR,got+1);
 check(!std::memcmp(got+1,one_d_border,sizeof(one_d_border)),"1D border state query");
 check(ctx->texture().border_color[2]==two_d_border_before_1d,"1D border update leaves 2D object state unchanged");
 const GLfloat one_d_wrap_t[]={GL_CLAMP};
 f(GL_TEXTURE_1D,GL_TEXTURE_WRAP_T,one_d_wrap_t);
 check(ctx->error==GL_NO_ERROR,"1D vector WRAP_T setter accepts CLAMP");
 get_tex_parameter_fv(GL_TEXTURE_1D,GL_TEXTURE_WRAP_T,got+1);
 check(got[1]==GL_CLAMP&&ctx->error==GL_NO_ERROR,"1D vector WRAP_T query roundtrip");
 const GLint invalid_wrap_r[]={GL_REPEAT};
 i(GL_TEXTURE_1D,GL_TEXTURE_WRAP_R,invalid_wrap_r);
 check(ctx->error==GL_INVALID_ENUM&&ctx->texture(GL_TEXTURE_1D).wrap_t==GL_CLAMP,
       "invalid 1D WRAP_R does not mutate valid WRAP_T state");ctx->error=GL_NO_ERROR;
 current=nullptr;delete ctx;std::puts("PASS texture vector ordinals, object border state, conversion, query guards, captured lists and errors; sampling and complete attribute restoration remain open");
}
