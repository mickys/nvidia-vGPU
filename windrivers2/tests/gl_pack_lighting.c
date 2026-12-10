#include "gl_pack.h"
static void triangle(void)
{
    glBegin(GL_TRIANGLES);
    glNormal3f(1,0,0); glVertex2i(0,0);
    glNormal3f(1,0,0); glVertex2i(64,0);
    glNormal3f(0,0,1); glVertex2i(0,64);
    glEnd();
}
static void draw(void)
{
    const GLfloat black[]={0,0,0,1}, white[]={1,1,1,1}, direction[]={0,0,1,0};
    glLightModelfv(GL_LIGHT_MODEL_AMBIENT,black);
    glLightfv(GL_LIGHT0,GL_POSITION,direction);
    glLightfv(GL_LIGHT0,GL_DIFFUSE,white);
    glMaterialfv(GL_FRONT,GL_DIFFUSE,white);
    glEnable(GL_LIGHT0); glEnable(GL_LIGHTING);
    glShadeModel(GL_FLAT); triangle();
    pixel(8,15,255,255,255,0);
    glClear(GL_COLOR_BUFFER_BIT);
    glShadeModel(GL_SMOOTH); triangle();
    pixel(8,15,62,62,62,2); pixel(8,47,189,189,189,2);
}
int main(void) { return run("gl-pack-lighting",0,0,draw); }
