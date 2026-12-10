#include "gl_pack.h"
static void draw(void)
{
    // One RGB pixel per row with an explicit fourth padding byte.
    const GLubyte rows[]={255,0,0,91,0,255,0,92};
    const GLubyte bits[]={0x80,0,0,0,0x40,0,0,0};
    glPixelStorei(GL_UNPACK_ALIGNMENT,4);
    glRasterPos2i(8,8); glDrawPixels(1,2,GL_RGB,GL_UNSIGNED_BYTE,rows);
    pixel(8,8,255,0,0,0); pixel(8,9,0,255,0,0);
    glRasterPos2i(16,8); glCopyPixels(8,8,1,2,GL_COLOR);
    pixel(16,8,255,0,0,0); pixel(16,9,0,255,0,0);
    glColor3f(0,0,1); glRasterPos2i(24,8);
    glBitmap(2,2,0,0,0,0,bits);
    pixel(24,8,0,0,255,0); pixel(25,9,0,0,255,0);
    pixel(25,8,0,0,0,0); pixel(24,9,0,0,0,0);
    GLuint texture;
    glGenTextures(1,&texture); glBindTexture(GL_TEXTURE_2D,texture);
    glCopyTexImage2D(GL_TEXTURE_2D,0,GL_RGB,16,8,1,2,0);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
    glTexEnvi(GL_TEXTURE_ENV,GL_TEXTURE_ENV_MODE,GL_REPLACE);
    glEnable(GL_TEXTURE_2D);
    glTexCoord2f(.5f,.25f); glRecti(32,8,40,16);
    glTexCoord2f(.5f,.75f); glRecti(40,8,48,16);
    pixel(36,12,255,0,0,0); pixel(44,12,0,255,0,0);
    glDeleteTextures(1,&texture);
}
int main(void) { return run("gl-pack-pixels",0,0,draw); }
