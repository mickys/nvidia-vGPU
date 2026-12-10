#include "gl_pack.h"
static void draw(void)
{
    GLuint list=glGenLists(1);
    glNewList(list,GL_COMPILE);
    glColor3f(1,0,0); glRecti(4,4,16,16);
    glEndList();
    pixel(8,8,0,0,0,0);
    glCallList(list); pixel(8,8,255,0,0,0);
    glTranslatef(24,0,0);
    glCallList(list); pixel(32,8,255,0,0,0);
    glNewList(list,GL_COMPILE_AND_EXECUTE);
    glColor3f(0,1,0); glRecti(4,4,16,16);
    glEndList();
    pixel(32,8,0,255,0,0);
    glLoadIdentity(); glCallList(list); pixel(8,8,0,255,0,0);
    glDeleteLists(list,1);
}
int main(void) { return run("gl-pack-lists",0,0,draw); }
