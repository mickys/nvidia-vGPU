#include "gl_pack.h"
static void sample(float s, int r, int g, int b, int tolerance)
{
    glClear(GL_COLOR_BUFFER_BIT);
    glTexCoord2f(s,0.5f); glRecti(0,0,64,64);
    pixel(32,32,r,g,b,tolerance);
}
static void draw(void)
{
    GLuint texture;
    const GLubyte rgba[]={255,0,0,255,0,0,255,255};
    const GLubyte rgb[]={0,255,0,255,255,0}, lum[]={64,192};
    glGenTextures(1,&texture); glBindTexture(GL_TEXTURE_2D,texture);
    glEnable(GL_TEXTURE_2D);
    glTexEnvi(GL_TEXTURE_ENV,GL_TEXTURE_ENV_MODE,GL_REPLACE);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_REPEAT);
    glPixelStorei(GL_UNPACK_ALIGNMENT,1);
    glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA,2,1,0,GL_RGBA,GL_UNSIGNED_BYTE,rgba);
    sample(1.25f,255,0,0,0);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP);
    sample(1.25f,0,0,255,0);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
    sample(0.5f,128,0,128,2);
    glTexImage2D(GL_TEXTURE_2D,0,GL_RGB,2,1,0,GL_RGB,GL_UNSIGNED_BYTE,rgb);
    sample(0.25f,0,255,0,0);
    glTexSubImage2D(GL_TEXTURE_2D,0,0,0,1,1,GL_RGB,GL_UNSIGNED_BYTE,rgb+3);
    sample(0.25f,255,255,0,0);
    glTexImage2D(GL_TEXTURE_2D,0,GL_LUMINANCE,2,1,0,GL_LUMINANCE,GL_UNSIGNED_BYTE,lum);
    sample(0.75f,192,192,192,1);
    glDeleteTextures(1,&texture);
}
int main(void) { return run("gl-pack-texture",0,0,draw); }
