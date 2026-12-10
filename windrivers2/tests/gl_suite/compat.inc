static void color(Color c){glColor4ub(c.r,c.g,c.b,c.a);}
static void quad(float l=-1,float b=-1,float r=1,float t=1,float z=0){
    glBegin(GL_QUADS);glVertex3f(l,b,z);glVertex3f(r,b,z);glVertex3f(r,t,z);glVertex3f(l,t,z);glEnd();
}
static void triangle(){glBegin(GL_TRIANGLES);glVertex2f(-1,-1);glVertex2f(1,-1);glVertex2f(-1,1);glEnd();}
static void tri_image(Color c){
    capture();for(int y=0;y<N;y++)for(int x=0;x<N;x++){if(x+y==127)continue;pixel(x,y,x+y<127?c:black);}
}
static void clear_test(){clear_color({17,63,129,211});solid({17,63,129,211});}
static void depth_clear(){
    glClearDepth(.25);glClear(GL_DEPTH_BUFFER_BIT);glEnable(GL_DEPTH_TEST);glDepthFunc(GL_LESS);
    color(red);quad(-1,-1,1,1,0);solid(black);quad(-1,-1,1,1,-.75);solid(red);
}
static void stencil_clear(){
    glClearStencil(0x35);glClear(GL_STENCIL_BUFFER_BIT);glEnable(GL_STENCIL_TEST);
    glStencilFunc(GL_EQUAL,0x34,255);color(red);quad();solid(black);
    glStencilFunc(GL_EQUAL,0x35,255);color(green);quad();solid(green);
}
static void immediate_tri(){color(red);triangle();tri_image(red);}
static void immediate_quad(){color(blue);quad(-.5,-.5,.5,.5);box(32,32,96,96,blue);}
static const GLfloat tri_xy[]={-1,-1,1,-1,-1,1};
static void arrays(bool vbo){
    GLushort ix[]={0,1,2};
    const void *verts=tri_xy,*indices=ix;
    if(vbo){
        auto gen=EXT(GENBUFFERS)("glGenBuffers");auto bind=EXT(BINDBUFFER)("glBindBuffer");auto data=EXT(BUFFERDATA)("glBufferData");
        GLuint ids[2];gen(2,ids);bind(GL_ARRAY_BUFFER,ids[0]);data(GL_ARRAY_BUFFER,sizeof(tri_xy),tri_xy,GL_STATIC_DRAW);
        bind(GL_ELEMENT_ARRAY_BUFFER,ids[1]);data(GL_ELEMENT_ARRAY_BUFFER,sizeof(ix),ix,GL_STATIC_DRAW);verts=indices=nullptr;
    }
    color(green);glEnableClientState(GL_VERTEX_ARRAY);glVertexPointer(2,GL_FLOAT,0,verts);
    if(vbo)glDrawElements(GL_TRIANGLES,3,GL_UNSIGNED_SHORT,indices);else glDrawArrays(GL_TRIANGLES,0,3);
    error_check("array draw");tri_image(green);
}
static void matrix(bool perspective){
    glMatrixMode(GL_PROJECTION);glLoadIdentity();
    if(perspective)glFrustum(-1,1,-1,1,1,10);else glOrtho(-2,2,-2,2,-4,4);
    glMatrixMode(GL_MODELVIEW);glLoadIdentity();glPushMatrix();glTranslatef(1,0,perspective?-2:0);
    color(green);quad(-.5,-.5,.5,.5);glPopMatrix();if(perspective)glTranslatef(0,0,-2);
    color(red);quad(-.5,-.5,.5,.5);capture();
    for(int y=0;y<N;y++)for(int x=0;x<N;x++)pixel(x,y,y>=48&&y<80?(x>=48&&x<80?red:x>=80&&x<112?green:black):black);
}
static void shade(bool smooth){
    glShadeModel(smooth?GL_SMOOTH:GL_FLAT);glBegin(GL_TRIANGLES);color(red);glVertex2f(-1,-1);
    color(green);glVertex2f(1,-1);color(blue);glVertex2f(-1,1);glEnd();capture();
    for(int y=0;y<N;y++)for(int x=0;x<N;x++){if(x+y>=127)continue;
        float g=(x+.5f)/N,b=(y+.5f)/N;pixel(x,y,smooth?Color{int(lround(255*(1-g-b))),int(lround(255*g)),int(lround(255*b))}:blue,1);}
}
static void depth_funcs(){
    glEnable(GL_DEPTH_TEST);const GLenum ops[]={GL_NEVER,GL_LESS,GL_EQUAL,GL_LEQUAL,GL_GREATER,GL_NOTEQUAL,GL_GEQUAL,GL_ALWAYS};
    for(int i=0;i<8;i++)for(int j=0;j<3;j++){
        // Window z values 0,1 compared against a buffer cleared to 1; endpoints are exact at every depth precision.
        bool eq=j==1,lt=j==0;glClearDepth(j==2?0:1);glClear(GL_DEPTH_BUFFER_BIT);clear_color(black);
        glDepthFunc(ops[i]);color(red);quad(-1,-1,1,1,lt?-1:1);
        bool pass=i==7||(i==1&&lt)||(i==2&&eq)||(i==3&&(lt||eq))||(i==4&&j==2)||(i==5&&!eq)||(i==6&&!lt);
        solid(pass?red:black);
    }
}
static void blend(int mode){
    clear_color({64,128,192,255});glEnable(GL_BLEND);
    glBlendFunc(mode==0?GL_SRC_ALPHA:mode==1?GL_ONE:GL_DST_COLOR,mode==0?GL_ONE_MINUS_SRC_ALPHA:mode==1?GL_ONE:GL_ZERO);
    color({192,64,32,128});quad();
    solid(mode==0?Color{128,96,112,191}:mode==1?Color{255,192,224,255}:Color{48,32,24,128},1);
}
static void scissor_case(){glEnable(GL_SCISSOR_TEST);glScissor(7,19,51,60);clear_color(green);box(7,19,58,79,green);}
static void viewport_case(){glViewport(9,13,44,55);color(red);quad();box(9,13,53,68,red);}
static void cull_case(){glEnable(GL_CULL_FACE);glCullFace(GL_BACK);glFrontFace(GL_CW);color(red);triangle();solid(black);
    glFrontFace(GL_CCW);triangle();tri_image(red);}
static void polygon_case(){glPolygonMode(GL_FRONT_AND_BACK,GL_LINE);color(red);quad(-.49,-.49,.51,.51);
    capture();rect(43,43,82,82,black);unsigned count=0;for(int y=30;y<=35;y++)if(image[(N*y+64)*4]==255)++count;
    require(count==1,"bottom horizontal edge must cover one row");}
static void tex_image(){
    GLuint t;glGenTextures(1,&t);glBindTexture(GL_TEXTURE_2D,t);
    const GLubyte data[]={255,0,0,255,0,255,0,255,0,0,255,255,255,255,255,255};
    glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,2,2,0,GL_RGBA,GL_UNSIGNED_BYTE,data);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
    glEnable(GL_TEXTURE_2D);glTexEnvi(GL_TEXTURE_ENV,GL_TEXTURE_ENV_MODE,GL_REPLACE);
}
static void texture(int mode){
    tex_image();color({128,64,32,255});float u=.25,v=.25;Color want=red;
    if(mode<3){
        GLenum wrap=mode==0?GL_REPEAT:mode==1?GL_CLAMP_TO_EDGE:GL_MIRRORED_REPEAT;
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,wrap);u=1.25;want=mode==0?red:green;
    }else if(mode==3){glTexEnvi(GL_TEXTURE_ENV,GL_TEXTURE_ENV_MODE,GL_MODULATE);u=v=.75;want={128,64,32};}
    else if(mode==4){u=.25;v=.75;want=blue;}
    else if(mode==5){GLubyte texel[]={37,93,15,255};glTexSubImage2D(GL_TEXTURE_2D,0,0,0,1,1,GL_RGBA,GL_UNSIGNED_BYTE,texel);want={37,93,15};}
    else if(mode==7 || mode==8){glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,mode==7?GL_CLAMP:GL_CLAMP_TO_BORDER);
        u=1.75f;want=mode==7?green:Color{0,0,0,0};}
    else {clear_color({9,73,137});glCopyTexSubImage2D(GL_TEXTURE_2D,0,0,0,16,16,1,1);clear_color(black);want={9,73,137};}
    error_check("texture configuration");glTexCoord2f(u,v);quad();solid(want);
}
static void alpha_case(){glEnable(GL_ALPHA_TEST);glAlphaFunc(GL_GREATER,.5f);color({255,0,0,64});quad();solid(black);
    color({0,255,0,192});quad();solid({0,255,0,192});}
static void list_case(){GLuint l=glGenLists(1);require(l,"glGenLists");glNewList(l,GL_COMPILE);color(red);quad(-1,-1,0,1);glEndList();
    solid(black);glCallList(l);box(0,0,64,128,red);glTranslatef(1,0,0);glCallList(l);solid(red);}
static void pack_case(bool bgr){clear_color({11,22,33,44});glPixelStorei(GL_PACK_ALIGNMENT,8);GLubyte bytes[32];memset(bytes,0x63,sizeof(bytes));
    glReadPixels(4,5,3,2,bgr?GL_BGR:GL_RGB,GL_UNSIGNED_BYTE,bytes);error_check(bgr?"BGR read":"RGB read");
    for(int y=0;y<2;y++)for(int x=0;x<3;x++)for(int k=0;k<3;k++){
        unsigned want=bgr?33-11*k:11+11*k,actual=bytes[y*16+3*x+k];if(actual!=want)
            throw std::runtime_error("pixel=("+std::to_string(4+x)+","+std::to_string(5+y)+") channel="+std::to_string(k)+" expected="+std::to_string(want)+" actual="+std::to_string(actual));}
    for(int i=9;i<16;i++)require(bytes[i]==0x63,"row padding overwritten");
    solid({11,22,33,44});}
