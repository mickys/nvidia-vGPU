// Local D3D11 fixture regression probes. The guest suite is built separately.
#define main gl_suite_main
#include "gl_suite.cpp"
#undef main

namespace suite {
static void check_vbo_elements()
{
    const GLfloat vertices[]={99,99,-1,-1,1,-1,-1,1};
    const GLushort indices[]={44,0,1,2};
    buffer(GL_ARRAY_BUFFER,vertices,sizeof(vertices));
    glVertexPointer(2,GL_FLOAT,0,reinterpret_cast<void*>(2*sizeof(GLfloat)));
    glEnableClientState(GL_VERTEX_ARRAY);
    buffer(GL_ARRAY_BUFFER,nullptr,4); // The pointer retains the previous binding.
    buffer(GL_ELEMENT_ARRAY_BUFFER,indices,sizeof(indices));
    color(blue);
    glDrawElements(GL_TRIANGLES,3,GL_UNSIGNED_SHORT,reinterpret_cast<void*>(sizeof(GLushort)));
    tri_image(blue);
}

static void check_tex_clamp_edge()
{
    tex_image();
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
    glTexCoord2f(.25f,-.25f);quad();solid(red);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_REPEAT);
    quad();solid(blue);
}

static void check_tex_border()
{
    tex_image();
    GLfloat border[]={0,1,1,1};
    tex_parameter_vector<GLfloat>(GL_TEXTURE_2D,GL_TEXTURE_BORDER_COLOR,border);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_BORDER);
    glTexCoord2f(.25f,-1.f);quad();solid({0,255,255});
}

static void check_tex_mirror()
{
    tex_image();
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_MIRRORED_REPEAT);
    glTexCoord2f(.25f,-.25f);quad();solid(red);
    glTexCoord2f(.25f,-.75f);quad();solid(blue);
}

static void check_read_bgr()
{
    clear_color({13,47,193,101});
    GLubyte result[16]={};
    glPixelStorei(GL_PACK_SKIP_PIXELS,1);
    glReadPixels(0,0,1,1,GL_BGRA,GL_UNSIGNED_BYTE,result);
    glPixelStorei(GL_PACK_SKIP_PIXELS,0);
    error_check("BGRA read");
    const GLubyte expected[]={0,0,0,0,193,47,13,101,0};
    require(!memcmp(result,expected,sizeof(expected)),"BGRA channels or pack skip");
}

static void check_sampler_objects()
{
    GLuint id=0;
    EXT(GENSAMPLERS)("glGenSamplers")(1,&id);
    auto exists=EXT(ISSAMPLER)("glIsSampler");
    require(id && exists(id),"new sampler");
    EXT(BINDSAMPLER)("glBindSampler")(0,id);
    GLint binding=-1;
    glGetIntegerv(GL_SAMPLER_BINDING,&binding);
    require(GLuint(binding)==id,"sampler binding");
    EXT(DELETESAMPLERS)("glDeleteSamplers")(1,&id);
    glGetIntegerv(GL_SAMPLER_BINDING,&binding);
    require(!binding && !exists(id),"deletion unbinds sampler");
}

static void check_primitive_restart()
{
    geometry();program();
    const GLubyte ix[]={19,0,1,2,19,19,3,4,5,19};
    buffer(GL_ELEMENT_ARRAY_BUFFER,ix,sizeof(ix));
    EXT(PRIMITIVERESTARTINDEX)("glPrimitiveRestartIndex")(19);
    glEnable(GL_PRIMITIVE_RESTART);
    glDrawElements(GL_TRIANGLES,sizeof(ix),GL_UNSIGNED_BYTE,nullptr);solid(green);
}

static void check_texture_array()
{
    geometry();texture_object(GL_TEXTURE_2D_ARRAY);
    const GLuint layers[]={0xff0000ff,0xffff0000,0xff00ff00};
    glPixelStorei(GL_UNPACK_SKIP_IMAGES,1);
    EXT(TEXIMAGE3D)("glTexImage3D")(GL_TEXTURE_2D_ARRAY,0,GL_RGBA8,1,1,2,0,GL_RGBA,GL_UNSIGNED_BYTE,layers);
    glPixelStorei(GL_UNPACK_SKIP_IMAGES,0);
    program(standard_vs,"uniform sampler2DArray t;out vec4 c;void main(){c=texture(t,vec3(.5,.5,0.));}");draw();solid(blue);
}

static void check_integer_texelfetch()
{
    geometry();texture_object(GL_TEXTURE_2D);
    const GLbyte value[]={-1,2,-3,4};
    glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8I,1,1,0,GL_RGBA_INTEGER,GL_BYTE,value);
    program(standard_vs,"uniform isampler2D t;out vec4 c;void main(){c=vec4(texelFetch(t,ivec2(0),0))/-4.;}");
    draw();solid({64,0,191,0},1);
    program(standard_vs,"uniform isampler2D t;out vec4 c;void main(){c=vec4(texelFetch(t,ivec2(0),0))/4.;}");
    draw();solid({0,128,0,255},1);
}

static void check_depth_clamp()
{
    geometry();program("layout(location=0) in vec2 pos;void main(){gl_Position=vec4(pos,-2.,1.);}");
    glEnable(GL_DEPTH_CLAMP);draw();solid(green);
    glDisable(GL_DEPTH_CLAMP);clear_color(black);draw();solid(black);
}

static void check_seamless_cube()
{
    geometry();texture_object(GL_TEXTURE_CUBE_MAP);
    for(unsigned i=0;i<6;++i){
        GLuint texels[4];std::fill_n(texels,4,i==0?0xff0000ff:0xffff0000);
        glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X+i,0,GL_RGBA8,2,2,0,GL_RGBA,GL_UNSIGNED_BYTE,texels);
    }
    glTexParameteri(GL_TEXTURE_CUBE_MAP,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
    glTexParameteri(GL_TEXTURE_CUBE_MAP,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
    program(standard_vs,"uniform samplerCube t;out vec4 c;void main(){c=texture(t,vec3(1.,0.,.99));}");
    draw();solid(red);
    glEnable(GL_TEXTURE_CUBE_MAP_SEAMLESS);draw();solid({130,0,125},2);
}

static const Case checks[]={
    {'A',"vbo-elements",check_vbo_elements},
    {'A',"tex-clamp-edge",check_tex_clamp_edge},
    {'A',"tex-border",check_tex_border},
    {'A',"tex-mirror",check_tex_mirror},
    {'A',"read-bgr",check_read_bgr},
    {'B',"sampler-objects",check_sampler_objects},
    {'B',"primitive-restart",check_primitive_restart},
    {'B',"texture-array",check_texture_array},
    {'B',"integer-texelfetch",check_integer_texelfetch},
    {'B',"depth-clamp",check_depth_clamp},
    {'B',"seamless-cube",check_seamless_cube},
};
}
int main(int argc,char **argv)
{
    using namespace suite;
    if(argc==3 && !strcmp(argv[1],"--child")){
        for(auto &c:checks)if(!strcmp(c.name,argv[2]))return child(c);
    }
    return 2;
}
