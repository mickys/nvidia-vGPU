#include "gl_pack.h"
static void draw(void)
{
    glPushMatrix();
    glTranslatef(24,0,0);
    glColor3f(1,0,0); glRecti(4,4,12,12);
    glPopMatrix();
    glColor3f(0,1,0); glRecti(4,4,12,12);
    glMatrixMode(GL_PROJECTION);
    glPushMatrix();
    glLoadIdentity();
    glFrustum(-1,1,-1,1,1,8);
    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glTranslatef(0,0,-2);
    glColor3f(0,0,1); glRectf(0,0,1,1);
    glPopMatrix();
    glMatrixMode(GL_PROJECTION);
    glPopMatrix();
    glColor3f(1,1,0); glRecti(50,50,60,60);
    pixel(32,8,255,0,0,0); pixel(8,8,0,255,0,0);
    pixel(40,40,0,0,255,0); pixel(54,54,255,255,0,0);
    pixel(49,40,0,0,0,0);
}
int main(void) { return run("gl-pack-matrix",0,0,draw); }
