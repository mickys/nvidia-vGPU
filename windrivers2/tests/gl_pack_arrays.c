#include "gl_pack.h"
static void draw(void)
{
    const GLfloat xy[][2]={{0,0},{64,0},{0,64},{64,64}};
    const GLubyte colors[][3]={{255,0,0},{0,255,0},{0,0,255},{255,255,0}};
    const GLushort indices[]={3,2,1};
    glVertexPointer(2,GL_FLOAT,0,xy);
    glColorPointer(3,GL_UNSIGNED_BYTE,0,colors);
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);
    glDrawElements(GL_TRIANGLES,3,GL_UNSIGNED_SHORT,indices);
    pixel(47,47,123,189,66,2);
    pixel(8,8,0,0,0,0);
}
int main(void) { return run("gl-pack-arrays",0,0,draw); }
