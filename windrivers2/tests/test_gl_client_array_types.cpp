#include <cstdio>
#include <cstdlib>
#include "../src/um/osvgpu_gl_icd.cpp"
static unsigned checks;
static void check(bool ok,const char *why){++checks;if(!ok){std::fprintf(stderr,"FAIL %s\n",why);std::exit(3);}}
static void close_value(float a,float b,const char *why){check(std::fabs(a-b)<0.000002f,why);}
using Pointer = void(APIENTRY*)(GLint,GLenum,GLsizei,const GLvoid*);
static Pointer vp,cp,tp;
static void(APIENTRY *interleave)(GLenum,GLsizei,const GLvoid*);

template<class T> static void typed(GLenum type,bool coordinate)
{
    const T coordinates[8]={T(0),T(1),T(-1),T(1),T(1),T(0),T(1),T(1)};
    const T maximum=std::is_floating_point_v<T>?T(1):std::numeric_limits<T>::max();
    const T colors[8]={T(0),maximum,T(0),maximum,maximum,T(0),maximum,T(0)};
    for(int stride_extra: {0,9}) {
        if(coordinate) for(int n=1;n<=4;++n) {
            GLubyte storage[128]={};const size_t stride=n*sizeof(T)+stride_extra;
            for(unsigned row=0;row<2;++row)memcpy(storage+1+row*stride,coordinates+row*4,n*sizeof(T));
            tp(n,type,stride_extra?static_cast<GLsizei>(stride):0,storage+1);
            check(current->error==GL_NO_ERROR,"legal typed texture-coordinate pointer");
            current->arrays.enabled=array_texcoord;const auto a=current->arrays.read(1);
            for(int k=0;k<4;++k)close_value(a.uv[k],k<n?float(coordinates[4+k]):k==3?1.0f:0.0f,"texture coordinates, all components and defaults");
            if(n>=2){vp(n,type,stride_extra?static_cast<GLsizei>(stride):0,storage+1);check(current->error==GL_NO_ERROR,"legal typed vertex pointer");current->arrays.enabled=array_vertex;const auto v=current->arrays.read(1);for(int k=0;k<4;++k)close_value(v.position[k],k<n?float(coordinates[4+k]):k==3?1.0f:0.0f,"vertex typed components and defaults");}
        }
        for(int n=3;n<=4;++n){
            GLubyte storage[128]={};const size_t stride=n*sizeof(T)+stride_extra;
            for(unsigned row=0;row<2;++row)memcpy(storage+1+row*stride,colors+row*4,n*sizeof(T));
            cp(n,type,stride_extra?static_cast<GLsizei>(stride):0,storage+1);check(current->error==GL_NO_ERROR,"legal typed color pointer");
            check(current->arrays.color.size()==n*sizeof(T),"color scalar element size");
            current->arrays.enabled=array_color;const auto c=current->arrays.read(1);
            for(int k=0;k<4;++k){float expected=k==3?1.0f:0.0f;if(k<n){if constexpr(std::is_integral_v<T>){if(colors[4+k]==std::numeric_limits<T>::max())expected=1;else if constexpr(std::is_signed_v<T>)expected=float(1.0/(2.0*std::numeric_limits<T>::max()+1));else expected=0;}else expected=float(colors[4+k]);}close_value(c.color[k],expected,"color normalization and alpha default");}
            GLint queried=-1;get_state(GL_COLOR_ARRAY_STRIDE,&queried);check(queried==(stride_extra?GLint(stride):0),"queried stride preserves specified zero");
        }
    }
    if constexpr(std::is_signed_v<T> && std::is_integral_v<T>){
        const T endpoints[4]={std::numeric_limits<T>::min(),T(0),std::numeric_limits<T>::max(),T(-1)};
        cp(4,type,0,endpoints);current->arrays.enabled=array_color;const auto c=current->arrays.read(0);
        close_value(c.color[0],-1,"signed color minimum");close_value(c.color[2],1,"signed color maximum");
        check(c.color[1]>0 && c.color[3]<0,"signed color zero and minus-one preserve half-step signs");
    }
}

struct ExpectedLayout {GLenum format;unsigned stride,vertex_offset,v,tex_count,color_offset,c,normal_offset;bool normal,bytes;};
static void layouts()
{
    // Explicit byte offsets from GL1.1 table2.5 for the Windows scalar ABI.
    const ExpectedLayout rows[]={
        {GL_V2F,8,0,2,0,0,0,0,false,false},{GL_V3F,12,0,3,0,0,0,0,false,false},
        {GL_C4UB_V2F,12,4,2,0,0,4,0,false,true},{GL_C4UB_V3F,16,4,3,0,0,4,0,false,true},
        {GL_C3F_V3F,24,12,3,0,0,3,0,false,false},{GL_N3F_V3F,24,12,3,0,0,0,0,true,false},
        {GL_C4F_N3F_V3F,40,28,3,0,0,4,16,true,false},{GL_T2F_V3F,20,8,3,2,0,0,0,false,false},
        {GL_T4F_V4F,32,16,4,4,0,0,0,false,false},{GL_T2F_C4UB_V3F,24,12,3,2,8,4,0,false,true},
        {GL_T2F_C3F_V3F,32,20,3,2,8,3,0,false,false},{GL_T2F_N3F_V3F,32,20,3,2,0,0,8,true,false},
        {GL_T2F_C4F_N3F_V3F,48,36,3,2,8,4,24,true,false},{GL_T4F_C4F_N3F_V4F,60,44,4,4,16,4,32,true,false},
    };
    const GLfloat vertex[4]={.1f,.2f,.3f,.4f},tex[4]={.7f,.8f,.9f,1},color[4]={.2f,.4f,.6f,.8f},normal[3]={0,0,1};
    const GLubyte bytecolor[4]={0,85,170,255};
    for(const auto &l:rows)for(unsigned extra:{0u,13u}){
        GLubyte storage[256]={};unsigned stride=l.stride+extra;auto *p=storage+1+stride;
        memcpy(p+l.vertex_offset,vertex,l.v*4);if(l.tex_count)memcpy(p,tex,l.tex_count*4);
        if(l.c)memcpy(p+l.color_offset,l.bytes?static_cast<const void*>(bytecolor):static_cast<const void*>(color),l.bytes?4:l.c*4);
        if(l.normal)memcpy(p+l.normal_offset,normal,12);
        current->arrays.enabled=array_edge|array_index|array_fog;const auto old=current->arrays;
        interleave(l.format,extra?GLsizei(stride):0,storage+1);check(current->error==GL_NO_ERROR,"all14 interleaved formats accepted");
        const auto &a=current->arrays;unsigned wanted=array_vertex|array_fog|(l.tex_count?unsigned(array_texcoord):0u)|(l.c?unsigned(array_color):0u)|(l.normal?unsigned(array_normal):0u);
        check(a.enabled==wanted,"interleaved enables and index/edge disable");check(a.vertex.base==reinterpret_cast<uintptr_t>(storage+1+l.vertex_offset)&&a.vertex.stride==stride,"interleaved vertex offset and stride");
        check(a.vertex.specified_stride==GLsizei(stride),"interleaved effective stride query");
        if(!l.tex_count)check(a.texcoord.base==old.texcoord.base,"disabled texture pointer retained");
        if(!l.c)check(a.color.base==old.color.base,"disabled color pointer retained");
        if(!l.normal)check(a.normal.base==old.normal.base,"disabled normal pointer retained");
        current->arrays.enabled&=~array_fog;const auto v=current->arrays.read(1);
        for(unsigned k=0;k<4;++k){close_value(v.position[k],k<l.v?vertex[k]:k==3?1.0f:0.0f,"interleaved vertex bytes");if(l.tex_count)close_value(v.uv[k],k<l.tex_count?tex[k]:k==3?1.0f:0.0f,"interleaved texture bytes");if(l.c)close_value(v.color[k],k<l.c?(l.bytes?bytecolor[k]/255.0f:color[k]):1.0f,"interleaved color bytes");}
        if(l.normal){close_value(v.normal.x,0,"interleaved normal x");close_value(v.normal.y,0,"interleaved normal y");close_value(v.normal.z,1,"interleaved normal z");}
    }
}

int main()
{
    auto *ctx=new Context(nullptr,1);ctx->list_space=new ListSpace;current=ctx;
    vp=reinterpret_cast<Pointer>(dispatch().slots[321]);cp=reinterpret_cast<Pointer>(dispatch().slots[308]);tp=reinterpret_cast<Pointer>(dispatch().slots[320]);interleave=reinterpret_cast<void(APIENTRY*)(GLenum,GLsizei,const GLvoid*)>(dispatch().slots[317]);
    typed<GLshort>(GL_SHORT,true);typed<GLint>(GL_INT,true);typed<GLfloat>(GL_FLOAT,true);typed<GLdouble>(GL_DOUBLE,true);
    typed<GLbyte>(GL_BYTE,false);typed<GLubyte>(GL_UNSIGNED_BYTE,false);typed<GLushort>(GL_UNSIGNED_SHORT,false);typed<GLuint>(GL_UNSIGNED_INT,false);
    // Distinct nonzero double components catch the previous one-component read.
    const GLdouble doubles[4]={.125,.25,.375,.5};vp(4,GL_DOUBLE,0,doubles);ctx->arrays.enabled=array_vertex;const auto d=ctx->arrays.read(0);for(unsigned k=0;k<4;++k)close_value(d.position[k],float(doubles[k]),"all double vertex components");
    layouts();
    const auto before=ctx->arrays;vp(3,GL_UNSIGNED_SHORT,0,doubles);check(ctx->error==GL_INVALID_ENUM&&ctx->arrays.vertex.base==before.vertex.base,"invalid vertex type preserves pointer");ctx->error=GL_NO_ERROR;
    cp(2,GL_FLOAT,0,doubles);check(ctx->error==GL_INVALID_VALUE&&ctx->arrays.color.base==before.color.base,"invalid color size preserves pointer");ctx->error=GL_NO_ERROR;
    tp(4,GL_FLOAT,-1,doubles);check(ctx->error==GL_INVALID_VALUE&&ctx->arrays.texcoord.base==before.texcoord.base,"negative stride preserves pointer");ctx->error=GL_NO_ERROR;
    interleave(0,0,doubles);check(ctx->error==GL_INVALID_ENUM&&ctx->arrays.enabled==before.enabled,"invalid interleaved format preserves enables");ctx->error=GL_NO_ERROR;
    interleave(GL_V2F,-1,doubles);check(ctx->error==GL_INVALID_VALUE&&ctx->arrays.vertex.base==before.vertex.base,"invalid interleaved stride preserves state");ctx->error=GL_NO_ERROR;
    push_client_attrib(GL_CLIENT_VERTEX_ARRAY_BIT);vp(4,GL_DOUBLE,0,doubles);pop_client_attrib();check(ctx->arrays.vertex.base==before.vertex.base,"client attrib restores typed pointers");
    new_list(99,GL_COMPILE);vp(4,GL_DOUBLE,0,doubles);end_list();check(ctx->arrays.vertex.base==reinterpret_cast<uintptr_t>(doubles),"pointer command executes during list compile");vp(2,GL_FLOAT,0,nullptr);call_list(99);check(!ctx->arrays.vertex.base,"pointer command not retained in display list");
    interleave(GL_T2F_C4UB_V3F,0,nullptr);GLvoid *pointer=nullptr;get_pointerv(GL_VERTEX_ARRAY_POINTER,&pointer);check(reinterpret_cast<uintptr_t>(pointer)==12,"interleaved null-base offset query");
    current=nullptr;delete ctx;std::printf("PASS typed client arrays and14 interleaved layouts: %u checks\n",checks);
}
