#include "gl_pack.h"
static void draw(void)
{
    glClearStencil(0); glClear(GL_STENCIL_BUFFER_BIT);
    glEnable(GL_STENCIL_TEST);
    glEnable(GL_SCISSOR_TEST); glScissor(8,8,24,24);
    glStencilFunc(GL_ALWAYS,3,255); glStencilOp(GL_KEEP,GL_KEEP,GL_REPLACE);
    glColorMask(GL_FALSE,GL_FALSE,GL_FALSE,GL_FALSE); glRecti(0,0,64,64);
    glDisable(GL_SCISSOR_TEST);
    glStencilFunc(GL_NEVER,0,255); glStencilOp(GL_INCR,GL_KEEP,GL_KEEP);
    glRecti(16,0,64,64);
    glStencilOp(GL_KEEP,GL_KEEP,GL_KEEP);
    glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);
    glStencilFunc(GL_EQUAL,4,255); glColor3f(1,0,0); glRecti(0,0,64,64);
    glStencilFunc(GL_EQUAL,3,255); glColor3f(0,1,0); glRecti(0,0,64,64);
    glStencilFunc(GL_EQUAL,1,255); glColor3f(0,0,1); glRecti(0,0,64,64);
    pixel(24,16,255,0,0,0); pixel(12,16,0,255,0,0);
    pixel(48,48,0,0,255,0); pixel(4,4,0,0,0,0);
}
int main(void) { return run("gl-pack-stencil",0,3,draw); }
