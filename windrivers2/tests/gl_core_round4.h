static const char *array_vs="#version 330 core\n"
    "layout(location=0) in vec2 pos;out float id;"
    "void main(){gl_Position=vec4(pos,0.0,1.0);gl_PointSize=8.0;id=float(gl_InstanceID+gl_VertexID);}";
static const char *array_fs="#version 330 core\n"
    "#extension GL_fake : enable\n#define COUNT 2\n#define SUM(x,y) ((x)+(y))\n"
    "#if defined(COUNT)\n#ifndef OMIT\n#define ACTIVE\n#endif\n#endif\n"
    "#ifdef ACTIVE\n#define SCALE 1.0\n#else\n#define SCALE 0.0\n#endif\n"
    "struct Paint{vec4 rgba;};struct Layer{Paint paint;};"
    "layout(std140) uniform Palette{vec4 unused;Layer entries[2];float gains[2];} palette;"
    "uniform vec4 colors[COUNT];uniform int iterations;uniform sampler2D images[2];"
    "in float id;out vec4 pixel;void main(){if(gl_FragCoord.x<32.0)discard;"
    "vec4 values[2];values[1]=colors[1];Paint p;p.rgba=palette.entries[1].paint.rgba;"
    "int k=0;for(int i=0;i<iterations;++i){k+=(i&1);}"
    "ivec2 dims=textureSize(images[1],0);"
    "pixel=SUM(p.rgba,values[k])*palette.gains[1]*SCALE+texelFetch(images[1],dims-ivec2(1),0)+vec4(id*0.0);}";
static int array_uniforms(GLuint program)
{
    LOAD(PFNGLGETUNIFORMLOCATIONPROC,glGetUniformLocation);
    LOAD(PFNGLUNIFORM4FVPROC,glUniform4fv);
    LOAD(PFNGLUNIFORM1IPROC,glUniform1i);
    LOAD(PFNGLGENBUFFERSPROC,glGenBuffers);
    LOAD(PFNGLBINDBUFFERPROC,glBindBuffer);
    LOAD(PFNGLBUFFERDATAPROC,glBufferData);
    LOAD(PFNGLBINDBUFFERBASEPROC,glBindBufferBase);
    LOAD(PFNGLGETUNIFORMINDICESPROC,glGetUniformIndices);
    LOAD(PFNGLGETACTIVEUNIFORMSIVPROC,glGetActiveUniformsiv);
    const GLchar *names[]={"Palette.entries[1].paint.rgba","Palette.gains[0]"};
    GLuint indices[2];GLint offsets[2],stride;
    glGetUniformIndices(program,2,names,indices);
    CHECK(indices[0]!=GL_INVALID_INDEX && indices[1]!=GL_INVALID_INDEX);
    glGetActiveUniformsiv(program,2,indices,GL_UNIFORM_OFFSET,offsets);
    glGetActiveUniformsiv(program,1,indices+1,GL_UNIFORM_ARRAY_STRIDE,&stride);
    CHECK(offsets[0]==32 && offsets[1]==48 && stride==16);
    GLuint ubo,tex;
    glGenBuffers(1,&ubo);glBindBuffer(GL_UNIFORM_BUFFER,ubo);
    float payload[20]={0};payload[8]=.5f;payload[16]=1.f;
    glBufferData(GL_UNIFORM_BUFFER,sizeof(payload),payload,GL_STATIC_DRAW);
    glBindBufferBase(GL_UNIFORM_BUFFER,0,ubo);
    CHECK(glGetUniformLocation(program,"colors")==glGetUniformLocation(program,"colors[0]"));
    const float colors[]={0,0,0,0,0,.25f,0,0};
    glUniform4fv(glGetUniformLocation(program,"colors"),2,colors);
    glUniform1i(glGetUniformLocation(program,"iterations"),2);
    glUniform1i(glGetUniformLocation(program,"images[1]"),0);
    glGenTextures(1,&tex);glBindTexture(GL_TEXTURE_2D,tex);
    const GLubyte blue[]={0,0,255,255};
    glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,1,1,0,GL_RGBA,GL_UNSIGNED_BYTE,blue);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
    glDrawArrays(GL_TRIANGLES,0,3);
    CHECK(pixel_matches(35,28,128,64,255,2) && pixel_matches(28,28,0,0,0,0));
    glEnable(GL_PROGRAM_POINT_SIZE);
    glDrawArrays(GL_POINTS,1,1);
    CHECK(pixel_matches(42,19,128,64,255,2));
    return 0;
}
static int timer_blit(void)
{
    LOAD(PFNGLGENQUERIESPROC,glGenQueries);
    LOAD(PFNGLBEGINQUERYPROC,glBeginQuery);
    LOAD(PFNGLENDQUERYPROC,glEndQuery);
    LOAD(PFNGLGETQUERYOBJECTUI64VPROC,glGetQueryObjectui64v);
    LOAD(PFNGLGENFRAMEBUFFERSPROC,glGenFramebuffers);
    LOAD(PFNGLBINDFRAMEBUFFERPROC,glBindFramebuffer);
    LOAD(PFNGLFRAMEBUFFERTEXTURE2DPROC,glFramebufferTexture2D);
    LOAD(PFNGLBLITFRAMEBUFFERPROC,glBlitFramebuffer);
    GLuint q,fbo,tex;
    glGenQueries(1,&q);glBeginQuery(GL_TIME_ELAPSED,q);
    glGenTextures(1,&tex);glBindTexture(GL_TEXTURE_2D,tex);
    const GLubyte data[]={255,0,0,255,0,0,255,255};
    glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,2,1,0,GL_RGBA,GL_UNSIGNED_BYTE,data);
    glGenFramebuffers(1,&fbo);glBindFramebuffer(GL_READ_FRAMEBUFFER,fbo);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,tex,0);
    glBlitFramebuffer(0,0,2,1,0,0,4,4,GL_COLOR_BUFFER_BIT,GL_LINEAR);
    glBindFramebuffer(GL_READ_FRAMEBUFFER,0);
    CHECK(pixel_matches(1,2,191,0,64,2));
    glBindFramebuffer(GL_READ_FRAMEBUFFER,fbo);
    glBlitFramebuffer(0,0,2,1,8,4,4,0,GL_COLOR_BUFFER_BIT,GL_NEAREST);
    glBindFramebuffer(GL_READ_FRAMEBUFFER,0);
    CHECK(pixel_matches(4,2,0,0,255,0) && pixel_matches(7,2,255,0,0,0));
    glEndQuery(GL_TIME_ELAPSED);
    GLuint64 elapsed=0;glGetQueryObjectui64v(q,GL_QUERY_RESULT,&elapsed);
    CHECK(elapsed>0 && glGetError()==GL_NO_ERROR);
    return 0;
}
static int compat_scene(void)
{
    glViewport(0,0,64,64);glClearColor(0,0,0,1);glClear(GL_COLOR_BUFFER_BIT);
    glMatrixMode(GL_PROJECTION);glLoadIdentity();glOrtho(-1,1,-1,1,-1,1);
    glMatrixMode(GL_MODELVIEW);glLoadIdentity();
    const float dir[]={0,0,1,0},red[]={1,0,0,1};
    glLightfv(GL_LIGHT0,GL_POSITION,dir);glEnable(GL_LIGHTING);glEnable(GL_LIGHT0);
    glMaterialfv(GL_FRONT_AND_BACK,GL_AMBIENT_AND_DIFFUSE,red);
    GLuint list=glGenLists(1);CHECK(list);glNewList(list,GL_COMPILE);
    glBegin(GL_TRIANGLES);glColor3f(1,1,1);glNormal3f(0,0,1);
    glVertex3f(-.5f,-.5f,0);glVertex3f(.5f,-.5f,0);glVertex3f(0,.5f,0);
    glEnd();glEndList();
    glPushMatrix();glTranslatef(.5f,0,0);glRotatef(180,0,0,1);glScalef(.5f,.5f,1);
    glCallList(list);glPopMatrix();
    CHECK(pixel_matches(48,32,255,0,0,2) && pixel_matches(32,32,0,0,0,0));
    CHECK(glGetError()==GL_NO_ERROR);
    return 0;
}
