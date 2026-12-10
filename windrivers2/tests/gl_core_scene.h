static const char *scene_vs[]={
    "#version 330 core\nlayout(location=0) in vec3 position;layout(location=1) in vec3 normal;"
    "layout(location=2) in vec2 uv;uniform mat4 rotation;out vec2 texcoord;flat out vec3 face;"
    "void main(){gl_Position=rotation*vec4(position,1.0);face=(rotation*vec4(normal,0.0)).xyz;texcoord=uv;}",
    "#version 330 core\nlayout(location=0) in vec2 pos;layout(location=1) in vec2 offset;"
    "layout(location=2) in vec4 color;flat out vec4 paint;"
    "void main(){gl_Position=vec4(pos+offset,0.0,1.0);paint=color;}",
    "#version 330 core\nlayout(location=0) in vec2 pos;void main(){gl_Position=vec4(pos,0.0,1.0);}",
    "#version 330 core\nlayout(location=0) in vec2 pos;layout(std140) uniform Scene {mat4 model;vec4 tint;};"
    "out vec4 paint;void main(){gl_Position=model*vec4(pos,0.0,1.0);paint=tint;}"
};
static const char *scene_fs[]={
    "#version 330 core\nin vec2 texcoord;flat in vec3 face;uniform sampler2D image;out vec4 pixel;"
    "float intensity(vec3 n){float d=dot(normalize(n),vec3(0.0,0.0,-1.0));"
    "if(d<0.0){d=0.0;}else{d=min(1.0,d);}float gain=0.0;for(int i=0;i<2;++i){gain+=0.375;}"
    "return clamp(0.25+gain*d,0.0,1.0);}"
    "void main(){pixel=vec4(textureLod(image,texcoord,1.0).rgb*intensity(face),1.0);}",
    "#version 330 core\nflat in vec4 paint;out vec4 pixel;void main(){pixel=paint;}",
    "#version 330 core\nlayout(location=0) out vec4 a;layout(location=1) out vec4 b;"
    "void main(){a=vec4(1.0,0.0,0.0,1.0);b=vec4(0.0,1.0,0.0,1.0);}",
    "#version 330 core\nin vec4 paint;out vec4 pixel;void main(){pixel=paint;}"
};

static int scene_probe(int piece)
{
    LOAD(PFNGLCREATESHADERPROC,glCreateShader);
    LOAD(PFNGLSHADERSOURCEPROC,glShaderSource);
    LOAD(PFNGLCOMPILESHADERPROC,glCompileShader);
    LOAD(PFNGLGETSHADERIVPROC,glGetShaderiv);
    LOAD(PFNGLGETSHADERINFOLOGPROC,glGetShaderInfoLog);
    LOAD(PFNGLCREATEPROGRAMPROC,glCreateProgram);
    LOAD(PFNGLATTACHSHADERPROC,glAttachShader);
    LOAD(PFNGLLINKPROGRAMPROC,glLinkProgram);
    LOAD(PFNGLGETPROGRAMIVPROC,glGetProgramiv);
    LOAD(PFNGLGETPROGRAMINFOLOGPROC,glGetProgramInfoLog);
    LOAD(PFNGLUSEPROGRAMPROC,glUseProgram);
    LOAD(PFNGLGENVERTEXARRAYSPROC,glGenVertexArrays);
    LOAD(PFNGLBINDVERTEXARRAYPROC,glBindVertexArray);
    LOAD(PFNGLGENBUFFERSPROC,glGenBuffers);
    LOAD(PFNGLBINDBUFFERPROC,glBindBuffer);
    LOAD(PFNGLBUFFERDATAPROC,glBufferData);
    LOAD(PFNGLVERTEXATTRIBPOINTERPROC,glVertexAttribPointer);
    LOAD(PFNGLENABLEVERTEXATTRIBARRAYPROC,glEnableVertexAttribArray);
    GLuint program=glCreateProgram(),vao,buffer;
    GLint ok=0;
    for(int stage=0;stage<2;++stage) {
        const char *src=stage?(piece==16?array_fs:scene_fs[piece-10]):(piece==16?array_vs:scene_vs[piece-10]);
        GLuint shader=glCreateShader(stage?GL_FRAGMENT_SHADER:GL_VERTEX_SHADER);
        glShaderSource(shader,1,&src,NULL);glCompileShader(shader);glGetShaderiv(shader,GL_COMPILE_STATUS,&ok);
        if(!ok) {char log[2048]={0};glGetShaderInfoLog(shader,sizeof(log),NULL,log);fprintf(stderr,"%s\n",log);}
        CHECK(ok);
        if(piece==16 && stage) {
            char log[2048]={0};glGetShaderInfoLog(shader,sizeof(log),NULL,log);
            CHECK(strstr(log,"1024") && strstr(log,"Ignored #extension"));
        }
        glAttachShader(program,shader);
    }
    glLinkProgram(program);glGetProgramiv(program,GL_LINK_STATUS,&ok);
    if(!ok){char log[2048]={0};glGetProgramInfoLog(program,sizeof(log),NULL,log);fprintf(stderr,"%s\n",log);}
    CHECK(ok);glUseProgram(program);
    glGenVertexArrays(1,&vao);glBindVertexArray(vao);
    glGenBuffers(1,&buffer);glBindBuffer(GL_ARRAY_BUFFER,buffer);
    const GLfloat triangle[]={-.35f,-.5f,.35f,-.5f,0,.5f};
    glBufferData(GL_ARRAY_BUFFER,sizeof(triangle),triangle,GL_STATIC_DRAW);
    glVertexAttribPointer(0,2,GL_FLOAT,GL_FALSE,0,NULL);glEnableVertexAttribArray(0);
    glViewport(0,0,64,64);glClearColor(0,0,0,1);glClear(GL_COLOR_BUFFER_BIT);
    if(piece==16) return array_uniforms(program);
    if(piece==10) {
        LOAD(PFNGLGENERATEMIPMAPPROC,glGenerateMipmap);
        LOAD(PFNGLACTIVETEXTUREPROC,glActiveTexture);
        LOAD(PFNGLGETUNIFORMLOCATIONPROC,glGetUniformLocation);
        LOAD(PFNGLUNIFORM1IPROC,glUniform1i);
        LOAD(PFNGLUNIFORMMATRIX4FVPROC,glUniformMatrix4fv);
        float vertices[36][8];
        static const int order[]={0,1,2,2,3,0};
        const int corner[][2]={{-1,-1},{1,-1},{1,1},{-1,1}};
        for(int face=0;face<6;++face) for(int i=0;i<6;++i) {
            float *v=vertices[face*6+i];
            int axis=face/2,sign=(face%2)?1:-1;
            memset(v,0,8*sizeof(float));
            v[axis]=sign*.5f;v[3+axis]=(float)sign;
            v[(axis+1)%3]=.5f*corner[order[i]][0];v[(axis+2)%3]=.5f*corner[order[i]][1];
            v[6]=.5f*(1+corner[order[i]][0]);v[7]=.5f*(1+corner[order[i]][1]);
        }
        glBufferData(GL_ARRAY_BUFFER,sizeof(vertices),vertices,GL_STATIC_DRAW);
        for(unsigned k=0;k<3;++k) {
            glVertexAttribPointer(k,k==2?2:3,GL_FLOAT,GL_FALSE,sizeof(vertices[0]),(void *)(uintptr_t)(k*3*sizeof(float)));
            glEnableVertexAttribArray(k);
        }
        GLuint tex;glActiveTexture(GL_TEXTURE2);glGenTextures(1,&tex);glBindTexture(GL_TEXTURE_2D,tex);
        const GLubyte data[]={255,0,64,255,0,255,64,255,0,255,64,255,255,0,64,255};
        glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,2,2,0,GL_RGBA,GL_UNSIGNED_BYTE,data);
        glGenerateMipmap(GL_TEXTURE_2D);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST_MIPMAP_NEAREST);
        glUniform1i(glGetUniformLocation(program,"image"),2);
        glActiveTexture(GL_TEXTURE0);
        glEnable(GL_DEPTH_TEST);glDepthFunc(GL_LESS);
        for(int frame=0;frame<2;++frame) {
            float c=frame?.5f:1,s=frame?.8660254f:0;
            const float m[]={c,0,-s,0, 0,1,0,0, s,0,c,0, 0,0,0,1};
            glClear(GL_COLOR_BUFFER_BIT|GL_DEPTH_BUFFER_BIT);
            glUniformMatrix4fv(glGetUniformLocation(program,"rotation"),1,GL_FALSE,m);
            glDrawArrays(GL_TRIANGLES,0,36);
            CHECK(pixel_matches(32,32,frame?115:128,frame?115:128,frame?58:64,3));
            CHECK(pixel_matches(3,3,0,0,0,0));
        }
    } else if(piece==11) {
        LOAD(PFNGLVERTEXATTRIBDIVISORPROC,glVertexAttribDivisor);
        LOAD(PFNGLDRAWARRAYSINSTANCEDPROC,glDrawArraysInstanced);
        LOAD(PFNGLDRAWELEMENTSINSTANCEDPROC,glDrawElementsInstanced);
        GLuint offsets,colors,ebo;glGenBuffers(1,&offsets);glBindBuffer(GL_ARRAY_BUFFER,offsets);
        const float xy[]={-.5f,0,.5f,0};glBufferData(GL_ARRAY_BUFFER,sizeof(xy),xy,GL_STATIC_DRAW);
        glVertexAttribPointer(1,2,GL_FLOAT,GL_FALSE,0,NULL);glEnableVertexAttribArray(1);glVertexAttribDivisor(1,1);
        glGenBuffers(1,&colors);glBindBuffer(GL_ARRAY_BUFFER,colors);
        const GLubyte rgba[]={255,0,0,255,0,128,255,255};glBufferData(GL_ARRAY_BUFFER,sizeof(rgba),rgba,GL_STATIC_DRAW);
        glVertexAttribPointer(2,4,GL_UNSIGNED_BYTE,GL_TRUE,0,NULL);glEnableVertexAttribArray(2);glVertexAttribDivisor(2,1);
        glGenBuffers(1,&ebo);glBindBuffer(GL_ELEMENT_ARRAY_BUFFER,ebo);
        const GLushort idx[]={0,1,2};glBufferData(GL_ELEMENT_ARRAY_BUFFER,sizeof(idx),idx,GL_STATIC_DRAW);
        for(int indexed=0;indexed<2;++indexed) {
            glClear(GL_COLOR_BUFFER_BIT);
            if(indexed) glDrawElementsInstanced(GL_TRIANGLES,3,GL_UNSIGNED_SHORT,NULL,2);
            else glDrawArraysInstanced(GL_TRIANGLES,0,3,2);
            CHECK(pixel_matches(16,30,255,0,0,1) && pixel_matches(48,30,0,128,255,1));
            CHECK(pixel_matches(32,30,0,0,0,0));
        }
    } else if(piece==12) {
        LOAD(PFNGLGENFRAMEBUFFERSPROC,glGenFramebuffers);
        LOAD(PFNGLBINDFRAMEBUFFERPROC,glBindFramebuffer);
        LOAD(PFNGLFRAMEBUFFERTEXTURE2DPROC,glFramebufferTexture2D);
        LOAD(PFNGLCHECKFRAMEBUFFERSTATUSPROC,glCheckFramebufferStatus);
        LOAD(PFNGLDRAWBUFFERSPROC,glDrawBuffers);
        GLuint fbo,colors[2];glGenFramebuffers(1,&fbo);glBindFramebuffer(GL_FRAMEBUFFER,fbo);glGenTextures(2,colors);
        const GLenum draw[]={GL_COLOR_ATTACHMENT0,GL_COLOR_ATTACHMENT1};
        for(int i=0;i<2;++i) {
            glBindTexture(GL_TEXTURE_2D,colors[i]);glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,64,64,0,GL_RGBA,GL_UNSIGNED_BYTE,NULL);
            glFramebufferTexture2D(GL_FRAMEBUFFER,draw[i],GL_TEXTURE_2D,colors[i],0);
        }
        glDrawBuffers(2,draw);CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER)==GL_FRAMEBUFFER_COMPLETE);
        glClear(GL_COLOR_BUFFER_BIT);glDrawArrays(GL_TRIANGLES,0,3);
        for(int i=0;i<2;++i) {
            glReadBuffer(draw[i]);CHECK(pixel_matches(32,30,i?0:255,i?255:0,0,1));
            CHECK(pixel_matches(3,3,0,0,0,0));
        }
    } else {
        LOAD(PFNGLGETUNIFORMBLOCKINDEXPROC,glGetUniformBlockIndex);
        LOAD(PFNGLUNIFORMBLOCKBINDINGPROC,glUniformBlockBinding);
        LOAD(PFNGLBINDBUFFERRANGEPROC,glBindBufferRange);
        LOAD(PFNGLMAPBUFFERRANGEPROC,glMapBufferRange);
        LOAD(PFNGLUNMAPBUFFERPROC,glUnmapBuffer);
        LOAD(PFNGLBUFFERSUBDATAPROC,glBufferSubData);
        LOAD(PFNGLGETUNIFORMINDICESPROC,glGetUniformIndices);
        LOAD(PFNGLGETACTIVEUNIFORMSIVPROC,glGetActiveUniformsiv);
        LOAD(PFNGLGETACTIVEUNIFORMBLOCKIVPROC,glGetActiveUniformBlockiv);
        GLuint ubo;glGenBuffers(1,&ubo);glBindBuffer(GL_UNIFORM_BUFFER,ubo);
        glBufferData(GL_UNIFORM_BUFFER,336,NULL,GL_DYNAMIC_DRAW);
        const float payload[]={1,0,0,0, 0,1,0,0, 0,0,1,0, .5f,0,0,1, .25f,.5f,.75f,1};
        void *mapped=glMapBufferRange(GL_UNIFORM_BUFFER,256,sizeof(payload),GL_MAP_WRITE_BIT|GL_MAP_INVALIDATE_RANGE_BIT);
        CHECK(mapped);memcpy(mapped,payload,sizeof(payload));CHECK(glUnmapBuffer(GL_UNIFORM_BUFFER));
        GLuint block=glGetUniformBlockIndex(program,"Scene");CHECK(block!=GL_INVALID_INDEX);
        GLint bytes=0,offsets[2]={-1,-1};
        const GLchar *members[]={"model","tint"};
        GLuint indices[2];
        glGetUniformIndices(program,2,members,indices);
        CHECK(indices[0]!=GL_INVALID_INDEX && indices[1]!=GL_INVALID_INDEX);
        glGetActiveUniformsiv(program,2,indices,GL_UNIFORM_OFFSET,offsets);
        glGetActiveUniformBlockiv(program,block,GL_UNIFORM_BLOCK_DATA_SIZE,&bytes);
        CHECK(offsets[0]==0 && offsets[1]==64 && bytes==80);
        glUniformBlockBinding(program,block,3);glBindBufferRange(GL_UNIFORM_BUFFER,3,ubo,256,sizeof(payload));
        glDrawArrays(GL_TRIANGLES,0,3);
        CHECK(pixel_matches(48,30,64,128,191,2) && pixel_matches(32,30,0,0,0,0));
        const float green[]={0,1,0,1};glBufferSubData(GL_UNIFORM_BUFFER,320,sizeof(green),green);
        glDrawArrays(GL_TRIANGLES,0,3);CHECK(pixel_matches(48,30,0,255,0,1));
    }
    CHECK(glGetError()==GL_NO_ERROR);
    return 0;
}
