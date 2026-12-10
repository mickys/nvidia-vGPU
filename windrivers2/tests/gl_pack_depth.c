#include "gl_pack.h"
static void draw(void)
{
    const GLenum funcs[]={GL_NEVER,GL_LESS,GL_EQUAL,GL_LEQUAL,GL_GREATER,GL_NOTEQUAL,GL_GEQUAL,GL_ALWAYS};
    // Columns test nearer, equal and farther fragments against stored depth 0.5.
    const int pass[][3]={{0,0,0},{1,0,0},{0,1,0},{1,1,0},{0,0,1},{1,0,1},{0,1,1},{1,1,1}};
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_ALWAYS);
    glColor3f(1,0,0); glRecti(0,0,64,64);
    glColor3f(0,1,0);
    for (int row=0; row<8; ++row) {
        glDepthFunc(funcs[row]);
        for (int col=0; col<3; ++col) {
            glPushMatrix(); glTranslatef(0,0,(1-col)*0.5f);
            glRecti(col*16,row*8,col*16+16,row*8+8);
            glPopMatrix();
            int green=pass[row][col];
            pixel(col*16+4,row*8+4,green?0:255,green?255:0,0,0);
        }
    }
}
int main(void) { return run("gl-pack-depth",16,0,draw); }
