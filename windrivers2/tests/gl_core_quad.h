static int pixel_matches(int x, int y, int r, int g, int b, int tolerance)
{
    GLubyte out[4] = {0};
    glReadPixels(x,y,1,1,GL_RGBA,GL_UNSIGNED_BYTE,out);
    if (abs(out[0]-r)<=tolerance && abs(out[1]-g)<=tolerance && abs(out[2]-b)<=tolerance) return 1;
    fprintf(stderr,"pixel (%d,%d) = (%u,%u,%u), expected (%d,%d,%d)\n",x,y,out[0],out[1],out[2],r,g,b);
    return 0;
}

static int quad_probe(int piece)
{
    if (piece == 9) {
        LOAD(PFNGLGETSTRINGIPROC,glGetStringi);
        GLint major=0,minor=0,count=0;
        glGetIntegerv(GL_MAJOR_VERSION,&major); glGetIntegerv(GL_MINOR_VERSION,&minor);
        glGetIntegerv(GL_NUM_EXTENSIONS,&count);
        CHECK(major==3 && minor==3 && count>0);
        int srgb=0;
        for (GLint i=0;i<count;++i) {
            const char *name=(const char *)glGetStringi(GL_EXTENSIONS,i);
            CHECK(name && *name && !strchr(name,' '));
            srgb |= !strcmp(name,"GL_EXT_framebuffer_sRGB");
        }
        CHECK(srgb && !glGetStringi(GL_EXTENSIONS,count) && glGetError()==GL_INVALID_VALUE);
    }
    LOAD(PFNGLCREATESHADERPROC,glCreateShader);
    LOAD(PFNGLSHADERSOURCEPROC,glShaderSource);
    LOAD(PFNGLCOMPILESHADERPROC,glCompileShader);
    LOAD(PFNGLGETSHADERIVPROC,glGetShaderiv);
    LOAD(PFNGLCREATEPROGRAMPROC,glCreateProgram);
    LOAD(PFNGLATTACHSHADERPROC,glAttachShader);
    LOAD(PFNGLLINKPROGRAMPROC,glLinkProgram);
    LOAD(PFNGLGETPROGRAMIVPROC,glGetProgramiv);
    LOAD(PFNGLUSEPROGRAMPROC,glUseProgram);
    LOAD(PFNGLGETUNIFORMLOCATIONPROC,glGetUniformLocation);
    LOAD(PFNGLUNIFORM1FPROC,glUniform1f);
    LOAD(PFNGLUNIFORM4FPROC,glUniform4f);
    LOAD(PFNGLUNIFORM1IPROC,glUniform1i);
    LOAD(PFNGLUNIFORMMATRIX4FVPROC,glUniformMatrix4fv);
    LOAD(PFNGLGENVERTEXARRAYSPROC,glGenVertexArrays);
    LOAD(PFNGLBINDVERTEXARRAYPROC,glBindVertexArray);
    LOAD(PFNGLGENBUFFERSPROC,glGenBuffers);
    LOAD(PFNGLBINDBUFFERPROC,glBindBuffer);
    LOAD(PFNGLBUFFERDATAPROC,glBufferData);
    LOAD(PFNGLVERTEXATTRIBPOINTERPROC,glVertexAttribPointer);
    LOAD(PFNGLENABLEVERTEXATTRIBARRAYPROC,glEnableVertexAttribArray);
    int textured=piece>=6, offscreen=piece==7 || piece==8;
    const char *vs_color="#version 330 core\nlayout(location=0) in vec4 pos;layout(location=1) in vec4 color;"
                         "uniform mat4 m;out vec4 v;void main(){gl_Position=m*pos;v=color;}";
    const char *vs_tex="#version 330 core\nlayout(location=0) in vec4 pos;layout(location=1) in vec2 uv;"
                       "uniform mat4 m;out vec2 v;void main(){gl_Position=m*pos;v=uv;}";
    const char *fs_color="#version 330 core\nin vec4 v;out vec4 pixel;uniform vec4 tint;uniform float gain;"
                         "void main(){pixel=v*tint*gain;}";
    const char *fs_tex="#version 330 core\nin vec2 v;out vec4 pixel;uniform sampler2D tex;uniform vec4 tint;"
                       "uniform float gain;void main(){pixel=texture(tex,v)*tint*gain;}";
    const char *source[]={textured?vs_tex:vs_color,textured?fs_tex:fs_color};
    GLuint program=glCreateProgram();
    GLint status=0;
    for (int i=0;i<2;++i) {
        GLuint shader=glCreateShader(i?GL_FRAGMENT_SHADER:GL_VERTEX_SHADER);
        glShaderSource(shader,1,source+i,NULL); glCompileShader(shader);
        glGetShaderiv(shader,GL_COMPILE_STATUS,&status); CHECK(status);
        glAttachShader(program,shader);
    }
    glLinkProgram(program); glGetProgramiv(program,GL_LINK_STATUS,&status); CHECK(status);
    glUseProgram(program);
    GLint matrix=glGetUniformLocation(program,"m"), tint=glGetUniformLocation(program,"tint");
    GLint gain=glGetUniformLocation(program,"gain");
    CHECK(matrix>=0 && tint>=0 && gain>=0 && glGetUniformLocation(program,"missing")==-1);
    glUniform1f(gain,textured?1.f:.5f);
    glUniform4f(tint,1.f,textured?1.f:.5f,1.f,1.f);

    // Non-square bounds distinguish the unrotated and quarter-turn frames.
    const GLfloat corners[4][8]={{-.75f,-.5f,0,0,1,1,1,1},{.75f,-.5f,1,0,1,1,1,1},
                                 {.75f,.5f,1,1,1,1,1,1},{-.75f,.5f,0,1,1,1,1,1}};
    const GLushort idx[]={99,0,1,2,2,3,0};
    GLuint vao,buf[2]; glGenVertexArrays(1,&vao); glBindVertexArray(vao);
    glGenBuffers(2,buf); glBindBuffer(GL_ARRAY_BUFFER,buf[0]);
    GLfloat expanded[6][8];
    for (int i=0;i<6;++i) memcpy(expanded[i],corners[idx[i+1]],sizeof(expanded[i]));
    if (piece==4) glBufferData(GL_ARRAY_BUFFER,sizeof(expanded),expanded,GL_STATIC_DRAW);
    else glBufferData(GL_ARRAY_BUFFER,sizeof(corners),corners,GL_STATIC_DRAW);
    glVertexAttribPointer(0,2,GL_FLOAT,GL_FALSE,sizeof(corners[0]),NULL);
    glVertexAttribPointer(1,textured?2:4,GL_FLOAT,GL_FALSE,sizeof(corners[0]),
                          (void *)(uintptr_t)((textured?2:4)*sizeof(float)));
    glEnableVertexAttribArray(0); glEnableVertexAttribArray(1);
    if (piece!=4) {
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER,buf[1]);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER,sizeof(idx),idx,GL_STATIC_DRAW);
        GLuint other;
        glGenVertexArrays(1,&other); glBindVertexArray(other);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER,0); glBindVertexArray(vao);
    }

    PFNGLBINDFRAMEBUFFERPROC bind_fbo=NULL;
    PFNGLBLITFRAMEBUFFERPROC blit=NULL;
    GLuint fbo=0;
    glViewport(0,0,64,64); glClearColor(0,1,0,1); glClear(GL_COLOR_BUFFER_BIT);
    if (offscreen) {
        LOAD(PFNGLGENFRAMEBUFFERSPROC,glGenFramebuffers);
        LOAD(PFNGLBINDFRAMEBUFFERPROC,glBindFramebuffer);
        LOAD(PFNGLFRAMEBUFFERTEXTURE2DPROC,glFramebufferTexture2D);
        LOAD(PFNGLCHECKFRAMEBUFFERSTATUSPROC,glCheckFramebufferStatus);
        LOAD(PFNGLBLITFRAMEBUFFERPROC,glBlitFramebuffer);
        bind_fbo=glBindFramebuffer; blit=glBlitFramebuffer;
        GLuint color;
        glGenTextures(1,&color); glBindTexture(GL_TEXTURE_2D,color);
        glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,64,64,0,GL_RGBA,GL_UNSIGNED_BYTE,NULL);
        glGenFramebuffers(1,&fbo); bind_fbo(GL_FRAMEBUFFER,fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,color,0);
        if (piece==8) {
            LOAD(PFNGLGENRENDERBUFFERSPROC,glGenRenderbuffers);
            LOAD(PFNGLBINDRENDERBUFFERPROC,glBindRenderbuffer);
            LOAD(PFNGLRENDERBUFFERSTORAGEPROC,glRenderbufferStorage);
            LOAD(PFNGLFRAMEBUFFERRENDERBUFFERPROC,glFramebufferRenderbuffer);
            GLuint z;
            glGenRenderbuffers(1,&z); glBindRenderbuffer(GL_RENDERBUFFER,z);
            glRenderbufferStorage(GL_RENDERBUFFER,GL_DEPTH_COMPONENT24,64,64);
            glFramebufferRenderbuffer(GL_FRAMEBUFFER,GL_DEPTH_ATTACHMENT,GL_RENDERBUFFER,z);
            glEnable(GL_DEPTH_TEST); glDepthFunc(GL_LESS); glClearDepth(1);
        }
        CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER)==GL_FRAMEBUFFER_COMPLETE);
    }
    if (textured) {
        GLuint image;
        const GLubyte texels[]={255,0,0,255,0,0,255,255,255,0,0,255,0,0,255,255};
        glGenTextures(1,&image); glBindTexture(GL_TEXTURE_2D,image);
        glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,2,2,0,GL_RGBA,GL_UNSIGNED_BYTE,texels);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
        GLint sampler=glGetUniformLocation(program,"tex"); CHECK(sampler>=0); glUniform1i(sampler,0);
    }
    for (int frame=0;frame<2;++frame) {
        GLfloat m[16]={1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
        if (frame) { m[0]=m[5]=0; m[1]=1; m[4]=-1; }
        glUniformMatrix4fv(matrix,1,GL_FALSE,m);
        glClearColor(0,0,0,1); glClear(GL_COLOR_BUFFER_BIT|(piece==8?GL_DEPTH_BUFFER_BIT:0));
        if (piece==4) glDrawArrays(GL_TRIANGLES,0,6);
        else glDrawElements(GL_TRIANGLES,6,GL_UNSIGNED_SHORT,(const void *)sizeof(GLushort));
        CHECK(pixel_matches(frame?32:12,frame?12:32,textured?255:128,textured?0:64,textured?0:128,2));
        CHECK(pixel_matches(frame?12:32,frame?32:12,0,0,0,0));
        if (textured) CHECK(pixel_matches(frame?32:52,frame?52:32,0,0,255,1));
        if (piece==8) {
            glUniform1f(gain,0); m[14]=.5f; glUniformMatrix4fv(matrix,1,GL_FALSE,m);
            glDrawElements(GL_TRIANGLES,6,GL_UNSIGNED_SHORT,(const void *)sizeof(GLushort));
            CHECK(pixel_matches(frame?32:12,frame?12:32,255,0,0,1));
            glUniform1f(gain,1);
        }
    }
    if (offscreen) {
        bind_fbo(GL_FRAMEBUFFER,0); CHECK(pixel_matches(32,12,0,255,0,0));
        bind_fbo(GL_READ_FRAMEBUFFER,fbo);
        blit(0,0,64,64,0,0,64,64,GL_COLOR_BUFFER_BIT,GL_NEAREST);
        bind_fbo(GL_READ_FRAMEBUFFER,0);
        CHECK(pixel_matches(32,12,255,0,0,1) && pixel_matches(32,52,0,0,255,1));
    }
    if (piece==6) {
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
        glDrawElements(GL_TRIANGLES,6,GL_UNSIGNED_SHORT,(const void *)sizeof(GLushort));
        CHECK(pixel_matches(32,32,122,0,133,4));
    }
    CHECK(glGetError()==GL_NO_ERROR);
    return 0;
}
