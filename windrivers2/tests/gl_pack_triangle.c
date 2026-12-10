#include "gl_pack.h"
static void draw(void)
{
    glClearColor(0,0,1,1);
    glClear(GL_COLOR_BUFFER_BIT);
    pixel(60,60,0,0,255,0);
    glClearColor(1,1,0,1);
    glClear(GL_COLOR_BUFFER_BIT);
    glShadeModel(GL_SMOOTH);
    glBegin(GL_TRIANGLES);
    glColor3f(1,0,0); glVertex2i(0,0);
    glColor3f(0,1,0); glVertex2i(64,0);
    glColor3f(0,0,1); glVertex2i(0,64);
    glEnd();
    pixel(15,15,131,62,62,2);
    pixel(60,60,255,255,0,0);
}
int main(void) { return run("gl-pack-triangle",0,0,draw); }
