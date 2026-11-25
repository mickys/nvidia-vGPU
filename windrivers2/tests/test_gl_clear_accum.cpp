#include <cstdio>
#include <cstdlib>
#include <climits>
#include <limits>
#include "../src/um/osvgpu_gl_icd.cpp"
static_assert(OSVGPU_GL_CLEAR_ACCUM==204,"Windows GL1.1 ABI ordinal");
static void check(bool value,const char *why){if(!value){std::fprintf(stderr,"FAIL %s GL=0x%x\n",why,current?current->error:0);std::exit(1);}}
static void values(GLfloat r,GLfloat g,GLfloat b,GLfloat a){GLfloat out[6]={9,9,9,9,17,19};get_state<GLfloat>(GL_ACCUM_CLEAR_VALUE,out);check(out[0]==r&&out[1]==g&&out[2]==b&&out[3]==a,"four signed accumulation clear values");check(out[4]==17&&out[5]==19,"query four-value bound");}
int main(){
 auto *ctx=new Context(nullptr,1);ctx->list_space=new ListSpace;current=ctx;
 auto fn=reinterpret_cast<void(APIENTRY*)(GLfloat,GLfloat,GLfloat,GLfloat)>(dispatch().slots[204]);
 check(dispatch().count==336&&fn&&dispatch().slots[204]!=dispatch().slots[205],"literal slot204 distinct from ClearIndex");
 values(0,0,0,0);fn(-4,4,-.25f,.5f);values(-1,1,-.25f,.5f);
 GLdouble d[6]={0,0,0,0,31,37};get_state<GLdouble>(GL_ACCUM_CLEAR_VALUE,d);check(d[0]==-1&&d[1]==1&&d[2]==-.25&&d[3]==.5&&d[4]==31&&d[5]==37,"double query exact signs fractions and bounds");
 GLint n[6]={0,0,0,0,41,43};get_state<GLint>(GL_ACCUM_CLEAR_VALUE,n);check(n[0]==INT_MIN&&n[1]==INT_MAX&&n[2]<0&&n[3]>0&&n[4]==41&&n[5]==43,"signed normalized integer query endpoints and bounds");
 fn(0,-.25f,.5f,0);GLboolean b[6]={2,2,2,2,5,7};get_state<GLboolean>(GL_ACCUM_CLEAR_VALUE,b);check(b[0]==GL_FALSE&&b[1]==GL_TRUE&&b[2]==GL_TRUE&&b[3]==GL_FALSE&&b[4]==5&&b[5]==7,"boolean query nonzero and bounds");
 fn(-std::numeric_limits<float>::infinity(),std::numeric_limits<float>::infinity(),-.25f,.5f);values(-1,1,-.25f,.5f);
 clear_color(.125f,.25f,.5f,.75f);fn(-.75f,.5f,.25f,-.125f);GLfloat color[4]={};get_state<GLfloat>(GL_COLOR_CLEAR_VALUE,color);check(color[0]==.125f&&color[1]==.25f&&color[2]==.5f&&color[3]==.75f,"accumulation state independent from color clear");
 push_attrib(GL_ACCUM_BUFFER_BIT);fn(0,0,0,0);pop_attrib();values(-.75f,.5f,.25f,-.125f);
 push_attrib(GL_COLOR_BUFFER_BIT);fn(.25f,-.5f,.75f,-1);pop_attrib();values(.25f,-.5f,.75f,-1);
 push_attrib(GL_ALL_ATTRIB_BITS);fn(1,1,1,1);pop_attrib();values(.25f,-.5f,.75f,-1);
 new_list(1204,GL_COMPILE);fn(-.5f,.25f,-.75f,1);end_list();values(.25f,-.5f,.75f,-1);call_list(1204);values(-.5f,.25f,-.75f,1);
 new_list(1205,GL_COMPILE_AND_EXECUTE);fn(.125f,-.25f,.5f,-.75f);end_list();values(.125f,-.25f,.5f,-.75f);fn(0,0,0,0);call_list(1205);values(.125f,-.25f,.5f,-.75f);
 ctx->drawing=true;fn(1,1,1,1);ctx->drawing=false;check(ctx->error==GL_INVALID_OPERATION,"Begin error");ctx->error=GL_NO_ERROR;values(.125f,-.25f,.5f,-.75f);
 auto *other=new Context(nullptr,1);current=other;values(0,0,0,0);current=ctx;
 for(int i=depth_free_format;i<=pixel_format_count;++i){auto p=describe_pixel_format(i);check(p.cAccumBits==0&&p.cAccumRedBits==0&&p.cAccumGreenBits==0&&p.cAccumBlueBits==0&&p.cAccumAlphaBits==0,"advertised formats have no accumulation attachment");}
 clear(GL_ACCUM_BUFFER_BIT);check(ctx->error==GL_NO_ERROR,"absent accumulation buffer clear is a legal no-op");values(.125f,-.25f,.5f,-.75f);
 current=nullptr;fn(1,1,1,1);delete other;delete ctx;
 std::puts("PASS glClearAccum ABI204 signed clamp, defaults, bounded four query types, context isolation, attribute groups, display lists, Begin error and absent-buffer clear. CPU implementation qualification only.");
}
