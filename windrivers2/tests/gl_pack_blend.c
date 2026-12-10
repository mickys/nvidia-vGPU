#include "gl_pack.h"
static void draw(void)
{
    glClearColor(0,0,1,1); glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_BLEND);
    glColor4f(1,0,0,0.25f);
    glBlendFunc(GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA); glRecti(0,0,16,16);
    glBlendFunc(GL_ONE,GL_ONE); glRecti(16,0,32,16);
    glBlendFunc(GL_ZERO,GL_ONE); glRecti(32,0,48,16);
    glBlendFunc(GL_ONE,GL_ZERO); glRecti(48,0,64,16);
    pixel(8,8,64,0,191,2); pixel(24,8,255,0,255,0);
    pixel(40,8,0,0,255,0); pixel(56,8,255,0,0,0);
}
int main(void) { return run("gl-pack-blend",0,0,draw); }
