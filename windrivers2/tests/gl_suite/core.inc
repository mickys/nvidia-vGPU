static GLuint buffer(GLenum target,const void *data,GLsizeiptr bytes){
    GLuint id;EXT(GENBUFFERS)("glGenBuffers")(1,&id);EXT(BINDBUFFER)("glBindBuffer")(target,id);
    EXT(BUFFERDATA)("glBufferData")(target,bytes,data,GL_STATIC_DRAW);return id;
}
static const float full[]={-1,-1,1,-1,-1,1, -1,1,1,-1,1,1};
static void geometry(const float *coords=full,size_t bytes=sizeof(full)){
    GLuint vao;EXT(GENVERTEXARRAYS)("glGenVertexArrays")(1,&vao);EXT(BINDVERTEXARRAY)("glBindVertexArray")(vao);
    buffer(GL_ARRAY_BUFFER,coords,bytes);EXT(VERTEXATTRIBPOINTER)("glVertexAttribPointer")(0,2,GL_FLOAT,GL_FALSE,0,nullptr);
    EXT(ENABLEVERTEXATTRIBARRAY)("glEnableVertexAttribArray")(0);
}
static const char *standard_vs="layout(location=0) in vec2 pos;void main(){gl_Position=vec4(pos,0.,1.);}";
static const char *green_fs="out vec4 c;void main(){c=vec4(0.,1.,0.,1.);}";
static GLuint program(const char *vs=standard_vs,const char *fs=green_fs,bool feedback=false){
    GLuint p=EXT(CREATEPROGRAM)("glCreateProgram")();
    for(int stage=0;stage<2;stage++){
        GLuint sh=EXT(CREATESHADER)("glCreateShader")(stage?GL_FRAGMENT_SHADER:GL_VERTEX_SHADER);
        std::string source="#version 330 core\n"+std::string(stage?fs:vs);auto src=source.c_str();
        EXT(SHADERSOURCE)("glShaderSource")(sh,1,&src,nullptr);EXT(COMPILESHADER)("glCompileShader")(sh);
        GLint good=0;EXT(GETSHADERIV)("glGetShaderiv")(sh,GL_COMPILE_STATUS,&good);
        if(!good){char log[512]={};EXT(GETSHADERINFOLOG)("glGetShaderInfoLog")(sh,sizeof(log),nullptr,log);
            throw std::runtime_error(std::string(stage?"fragment":"vertex")+" compile: "+log);}
        EXT(ATTACHSHADER)("glAttachShader")(p,sh);
    }
    if(feedback){const char *v="captured";EXT(TRANSFORMFEEDBACKVARYINGS)("glTransformFeedbackVaryings")(p,1,&v,GL_INTERLEAVED_ATTRIBS);}
    EXT(LINKPROGRAM)("glLinkProgram")(p);GLint good=0;EXT(GETPROGRAMIV)("glGetProgramiv")(p,GL_LINK_STATUS,&good);
    if(!good){char log[512]={};EXT(GETPROGRAMINFOLOG)("glGetProgramInfoLog")(p,sizeof(log),nullptr,log);
        throw std::runtime_error(std::string("link: ")+log);}
    EXT(USEPROGRAM)("glUseProgram")(p);return p;
}
static void draw(){glDrawArrays(GL_TRIANGLES,0,6);error_check("draw");}
static void core_vao(){geometry(tri_xy,sizeof(tri_xy));program();glDrawArrays(GL_TRIANGLES,0,3);tri_image(green);}
static void uniform_case(bool block){
    geometry();GLuint p=program(standard_vs,block?"layout(std140) uniform Paint{vec4 ink;};out vec4 c;void main(){c=ink;}":
        "uniform vec4 ink;out vec4 c;void main(){c=ink;}");
    if(block){float ink[]={.25f,.5f,.75f,1};GLuint b=buffer(GL_UNIFORM_BUFFER,ink,sizeof(ink));
        GLuint idx=EXT(GETUNIFORMBLOCKINDEX)("glGetUniformBlockIndex")(p,"Paint");require(idx!=GL_INVALID_INDEX,"missing Paint");
        EXT(UNIFORMBLOCKBINDING)("glUniformBlockBinding")(p,idx,3);EXT(BINDBUFFERBASE)("glBindBufferBase")(GL_UNIFORM_BUFFER,3,b);}
    else{GLint l=EXT(GETUNIFORMLOCATION)("glGetUniformLocation")(p,"ink");require(l>=0,"missing ink");EXT(UNIFORM4F)("glUniform4f")(l,.25,.5,.75,1);}
    draw();solid({64,128,191},1);
}
static void instanced(){
    geometry();program("layout(location=0) in vec2 pos;flat out int id;void main(){id=gl_InstanceID;"
        "gl_Position=vec4(pos.x*.5+float(id)-.5,pos.y,0.,1.);}","flat in int id;out vec4 c;void main(){"
        "if(id==0)c=vec4(1.,0.,0.,1.);else c=vec4(0.,0.,1.,1.);}");
    EXT(DRAWARRAYSINSTANCED)("glDrawArraysInstanced")(GL_TRIANGLES,0,6,2);box(0,0,64,128,red,blue);
}
static GLuint texture_object(GLenum target){
    GLuint id;glGenTextures(1,&id);glBindTexture(target,id);glTexParameteri(target,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
    glTexParameteri(target,GL_TEXTURE_MAG_FILTER,GL_NEAREST);return id;
}
static GLuint fbo(int attachments){
    GLuint f;EXT(GENFRAMEBUFFERS)("glGenFramebuffers")(1,&f);EXT(BINDFRAMEBUFFER)("glBindFramebuffer")(GL_FRAMEBUFFER,f);
    for(int i=0;i<attachments;i++){GLuint t=texture_object(GL_TEXTURE_2D);
        glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,N,N,0,GL_RGBA,GL_UNSIGNED_BYTE,nullptr);
        EXT(FRAMEBUFFERTEXTURE2D)("glFramebufferTexture2D")(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0+i,GL_TEXTURE_2D,t,0);}
    require(EXT(CHECKFRAMEBUFFERSTATUS)("glCheckFramebufferStatus")(GL_FRAMEBUFFER)==GL_FRAMEBUFFER_COMPLETE,"incomplete color framebuffer");
    return f;
}
static void mrt(){geometry();fbo(2);GLenum draws[]={GL_COLOR_ATTACHMENT0,GL_COLOR_ATTACHMENT1};EXT(DRAWBUFFERS)("glDrawBuffers")(2,draws);
    program(standard_vs,"layout(location=0) out vec4 a;layout(location=1) out vec4 b;void main(){a=vec4(1.,0.,0.,1.);b=vec4(0.,0.,1.,1.);}");draw();
    glReadBuffer(draws[0]);solid(red);glReadBuffer(draws[1]);solid(blue);}
static void rb_depth(){
    geometry();program();fbo(1);GLuint rb;EXT(GENRENDERBUFFERS)("glGenRenderbuffers")(1,&rb);
    EXT(BINDRENDERBUFFER)("glBindRenderbuffer")(GL_RENDERBUFFER,rb);EXT(RENDERBUFFERSTORAGE)("glRenderbufferStorage")(GL_RENDERBUFFER,GL_DEPTH_COMPONENT24,N,N);
    EXT(FRAMEBUFFERRENDERBUFFER)("glFramebufferRenderbuffer")(GL_FRAMEBUFFER,GL_DEPTH_ATTACHMENT,GL_RENDERBUFFER,rb);
    require(EXT(CHECKFRAMEBUFFERSTATUS)("glCheckFramebufferStatus")(GL_FRAMEBUFFER)==GL_FRAMEBUFFER_COMPLETE,"incomplete depth framebuffer");
    glEnable(GL_DEPTH_TEST);glDepthFunc(GL_LESS);clear_color(black);glClearDepth(.25);glClear(GL_DEPTH_BUFFER_BIT);draw();solid(black);
    glClearDepth(.75);glClear(GL_DEPTH_BUFFER_BIT);draw();solid(green);
}
static void blit_case(){
    fbo(1);clear_color(red);glEnable(GL_SCISSOR_TEST);glScissor(0,0,32,N);clear_color(blue);glDisable(GL_SCISSOR_TEST);
    EXT(BINDFRAMEBUFFER)("glBindFramebuffer")(GL_DRAW_FRAMEBUFFER,0);clear_color(black);
    EXT(BLITFRAMEBUFFER)("glBlitFramebuffer")(0,0,64,N,128,0,0,N,GL_COLOR_BUFFER_BIT,GL_NEAREST);
    EXT(BINDFRAMEBUFFER)("glBindFramebuffer")(GL_READ_FRAMEBUFFER,0);box(0,0,64,128,red,blue);
}
static void int_tex(){
    geometry();texture_object(GL_TEXTURE_2D);const GLubyte data[]={0,255,0,255, 17,93,207,255};
    glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8UI,2,1,0,GL_RGBA_INTEGER,GL_UNSIGNED_BYTE,data);error_check("RGBA8UI upload");
    program(standard_vs,"uniform usampler2D t;out vec4 c;void main(){c=vec4(texelFetch(t,ivec2(1,0),0))/255.;}");draw();solid({17,93,207});
}
static void array_tex(){
    geometry();texture_object(GL_TEXTURE_2D_ARRAY);GLubyte data[]={255,0,0,255, 0,0,255,255};
    EXT(TEXIMAGE3D)("glTexImage3D")(GL_TEXTURE_2D_ARRAY,0,GL_RGBA8,1,1,2,0,GL_RGBA,GL_UNSIGNED_BYTE,data);
    error_check("two-layer upload");
    program(standard_vs,"uniform sampler2DArray t;out vec4 c;void main(){c=texture(t,vec3(.5,.5,1.));}");draw();solid(blue);
}
static const Color faces[]={red,green,blue,white,{255,0,255},{255,255,0}};
static void cube(bool seamless){
    geometry();texture_object(GL_TEXTURE_CUBE_MAP);
    for(int i=0;i<6;i++){GLubyte data[16];for(int j=0;j<4;j++){data[4*j]=faces[i].r;data[4*j+1]=faces[i].g;data[4*j+2]=faces[i].b;data[4*j+3]=255;}
        glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X+i,0,GL_RGBA8,2,2,0,GL_RGBA,GL_UNSIGNED_BYTE,data);}
    GLuint p=program(standard_vs,"uniform samplerCube t;uniform vec3 direction;out vec4 c;void main(){c=texture(t,direction);}");
    int loc=EXT(GETUNIFORMLOCATION)("glGetUniformLocation")(p,"direction");require(loc>=0,"direction uniform");
    auto dir=EXT(UNIFORM3F)("glUniform3f");
    if(seamless){glEnable(GL_TEXTURE_CUBE_MAP_SEAMLESS);error_check("seamless enable");
        glTexParameteri(GL_TEXTURE_CUBE_MAP,GL_TEXTURE_MAG_FILTER,GL_LINEAR);glTexParameteri(GL_TEXTURE_CUBE_MAP,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
        dir(loc,1,0,1);draw();solid({255,0,128},1);}
    else for(int i=0;i<6;i++){float axis[3]={};axis[i/2]=i%2?-1:1;dir(loc,axis[0],axis[1],axis[2]);draw();solid(faces[i]);}
}
static void mip(){
    geometry();texture_object(GL_TEXTURE_2D);
    // Mipmap generation allows implementation-dependent reduction. Constant channels and a uniform 2x2 image are invariant.
    const GLuint data[]={0xff00ff00,0xff00ff00,0xff00ff00,0xff00ff00};
    glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,2,2,0,GL_RGBA,GL_UNSIGNED_BYTE,data);
    EXT(GENERATEMIPMAP)("glGenerateMipmap")(GL_TEXTURE_2D);
    const GLuint changed[]={0xff0000ff,0xff0000ff,0xff0000ff,0xff0000ff};
    glTexSubImage2D(GL_TEXTURE_2D,0,0,0,2,2,GL_RGBA,GL_UNSIGNED_BYTE,changed);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST_MIPMAP_NEAREST);
    program(standard_vs,"uniform sampler2D t;out vec4 c;void main(){c=textureLod(t,vec2(.25),1.);}");draw();solid(green);
}
static void srgb(){geometry();program(standard_vs,"out vec4 c;void main(){c=vec4(.5,.25,0.,1.);}");
    glEnable(GL_FRAMEBUFFER_SRGB);draw();solid({188,137,0},1);}
static void restart(){
    // Two separated strips. Joining them would paint the center gap.
    float p[]={-1,-1,-.5f,-1,-1,1,-.5f,1, .5f,-1,1,-1,.5f,1,1,1};
    geometry(p,sizeof(p));program();GLushort ix[]={0,1,2,3,65535,4,5,6,7};
    buffer(GL_ELEMENT_ARRAY_BUFFER,ix,sizeof(ix));EXT(PRIMITIVERESTARTINDEX)("glPrimitiveRestartIndex")(65535);
    glEnable(GL_PRIMITIVE_RESTART);glDrawElements(GL_TRIANGLE_STRIP,9,GL_UNSIGNED_SHORT,nullptr);
    box(32,0,96,128,black,green);
}
static void feedback(){
    geometry(tri_xy,sizeof(tri_xy));program("layout(location=0) in vec2 pos;out vec2 captured;void main(){captured=pos;gl_Position=vec4(pos,0.,1.);}",green_fs,true);
    auto id=buffer(GL_TRANSFORM_FEEDBACK_BUFFER,nullptr,sizeof(tri_xy));
    EXT(BINDBUFFERBASE)("glBindBufferBase")(GL_TRANSFORM_FEEDBACK_BUFFER,0,id);
    EXT(BEGINTRANSFORMFEEDBACK)("glBeginTransformFeedback")(GL_TRIANGLES);glDrawArrays(GL_TRIANGLES,0,3);
    EXT(ENDTRANSFORMFEEDBACK)("glEndTransformFeedback")();error_check("feedback draw");
    auto data=EXT(MAPBUFFERRANGE)("glMapBufferRange")(GL_TRANSFORM_FEEDBACK_BUFFER,0,sizeof(tri_xy),GL_MAP_READ_BIT);
    require(data && !memcmp(data,tri_xy,sizeof(tri_xy)),"captured positions differ");EXT(UNMAPBUFFER)("glUnmapBuffer")(GL_TRANSFORM_FEEDBACK_BUFFER);tri_image(green);
}
static void query_case(bool timer){
    geometry();program();GLuint q;EXT(GENQUERIES)("glGenQueries")(1,&q);
    GLenum target=timer?GL_TIME_ELAPSED:GL_SAMPLES_PASSED;
    EXT(BEGINQUERY)("glBeginQuery")(target,q);draw();EXT(ENDQUERY)("glEndQuery")(target);
    GLuint64 n=~GLuint64(0);EXT(GETQUERYOBJECTUI64V)("glGetQueryObjectui64v")(q,GL_QUERY_RESULT,&n);
    if(timer){GLint bits=0;EXT(GETQUERYIV)("glGetQueryiv")(target,GL_QUERY_COUNTER_BITS,&bits);
        require(bits>=0 && n!=~GLuint64(0) && (!bits?n==0:true),"invalid timer result");}
    else require(n==N*N,"samples expected=16384 actual="+std::to_string(n));
    solid(green);
}
static void sync_case(){
    geometry();program();draw();GLsync fence=EXT(FENCESYNC)("glFenceSync")(GL_SYNC_GPU_COMMANDS_COMPLETE,0);require(fence,"null fence");
    auto s=EXT(CLIENTWAITSYNC)("glClientWaitSync")(fence,GL_SYNC_FLUSH_COMMANDS_BIT,5000000000ULL);
    require(s==GL_ALREADY_SIGNALED||s==GL_CONDITION_SATISFIED,"fence wait failed");EXT(DELETESYNC)("glDeleteSync")(fence);solid(green);
}
static void stencil_ops(){
    geometry();program();glEnable(GL_STENCIL_TEST);
    struct Op{GLenum op;int initial,want;};const Op ops[]={{GL_KEEP,83,83},{GL_ZERO,83,0},{GL_REPLACE,83,9},{GL_INCR,255,255},
        {GL_DECR,0,0},{GL_INVERT,0x55,0xaa},{GL_INCR_WRAP,255,0},{GL_DECR_WRAP,0,255}};
    for(auto o:ops){glClearStencil(o.initial);glClear(GL_STENCIL_BUFFER_BIT);glStencilMask(255);
        glStencilFunc(GL_ALWAYS,9,255);glStencilOp(GL_KEEP,GL_KEEP,o.op);draw();
        clear_color(black);glStencilOp(GL_KEEP,GL_KEEP,GL_KEEP);glStencilFunc(GL_EQUAL,o.want,255);draw();solid(green);}
}
static void clamp_depth(){
    geometry();program("layout(location=0) in vec2 pos;void main(){gl_Position=vec4(pos,2.,1.);}");
    draw();solid(black);glEnable(GL_DEPTH_CLAMP);error_check("depth clamp enable");draw();solid(green);
}
static void sampler(){
    geometry();GLuint s;EXT(GENSAMPLERS)("glGenSamplers")(1,&s);texture_object(GL_TEXTURE_2D);
    GLubyte data[]={255,0,0,255,0,255,0,255};glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,2,1,0,GL_RGBA,GL_UNSIGNED_BYTE,data);
    auto set=EXT(SAMPLERPARAMETERI)("glSamplerParameteri");set(s,GL_TEXTURE_MAG_FILTER,GL_NEAREST);set(s,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
    set(s,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_REPEAT);
    auto bind=EXT(BINDSAMPLER)("glBindSampler");bind(0,s);program(standard_vs,"uniform sampler2D t;out vec4 c;void main(){c=texture(t,vec2(1.25,.5));}");
    draw();solid(green);bind(0,0);draw();solid(red);
}
