#include <cstdio>
#include <cstdlib>
#include <climits>
#include "../src/um/osvgpu_gl_icd.cpp"
static void check(bool ok, const char *why) { if (!ok) { std::fprintf(stderr, "%s\n", why); std::exit(1); } }
int main() {
    auto *ctx = new Context(nullptr, 1); ctx->list_space = new ListSpace; current = ctx;
    const auto &slots = dispatch().slots;
    auto scalar = reinterpret_cast<void (APIENTRY *)(GLenum, GLenum, GLint)>(slots[171]);
    auto vector = reinterpret_cast<void (APIENTRY *)(GLenum, GLenum, const GLint *)>(slots[172]);
    auto query = reinterpret_cast<void (APIENTRY *)(GLenum, GLenum, GLfloat *)>(slots[OSVGPU_GL_GET_MATERIALFV]);
    auto queryi = reinterpret_cast<void (APIENTRY *)(GLenum, GLenum, GLint *)>(slots[OSVGPU_GL_GET_MATERIALIV]);
    GLfloat f[5] = {-7,-7,-7,-7,-7}; GLint iv[4] = {-7,-7,-7,-7};
    query(GL_FRONT, GL_COLOR_INDEXES, f); check(f[0]==0 && f[1]==1 && f[2]==1 && f[3]==-7, "index defaults and arity");
    const GLint color[4] = {INT_MIN, 0, INT_MAX, INT_MAX/2};
    vector(GL_FRONT_AND_BACK, GL_AMBIENT_AND_DIFFUSE, color);
    for (GLenum face : {GL_FRONT, GL_BACK}) for (GLenum pname : {GL_AMBIENT, GL_DIFFUSE}) {
        query(face,pname,f); check(f[0]==-1 && f[1]>0 && f[1]<1e-9f && f[2]==1 && f[3]>.49f && f[3]<.51f && f[4]==-7,"signed normalization and both faces");
    }
    for (GLenum pname : {GL_SPECULAR, GL_EMISSION}) { vector(GL_FRONT,pname,color); query(GL_FRONT,pname,f); check(f[0]==-1 && f[2]==1,"color parameter"); }
    for (GLint exponent : {0,128}) { scalar(GL_FRONT,GL_SHININESS,exponent); query(GL_FRONT,GL_SHININESS,f); check(f[0]==exponent,"scalar exponent endpoints"); }
    const GLint exponent[1]={77}; vector(GL_FRONT,GL_SHININESS,exponent); query(GL_FRONT,GL_SHININESS,f); check(f[0]==77,"one-component integer vector");
    scalar(GL_FRONT,GL_SHININESS,64); query(GL_FRONT,GL_SHININESS,f); check(f[0]==64,"scalar shininess");
    scalar(GL_FRONT,GL_SHININESS,129); check(ctx->error==GL_INVALID_VALUE && ctx->front_material.shininess==64,"invalid scalar unchanged"); ctx->error=GL_NO_ERROR;
    const GLint invalid_exponent[1]={-1}; vector(GL_FRONT,GL_SHININESS,invalid_exponent); check(ctx->error==GL_INVALID_VALUE && ctx->front_material.shininess==64,"negative vector exponent unchanged"); ctx->error=GL_NO_ERROR;
    scalar(GL_FRONT,GL_DIFFUSE,1); check(ctx->error==GL_INVALID_ENUM,"invalid scalar pname"); ctx->error=GL_NO_ERROR;
    const GLint indexes[3]={3,7,11}; vector(GL_BACK,GL_COLOR_INDEXES,indexes); queryi(GL_BACK,GL_COLOR_INDEXES,iv); check(iv[0]==3 && iv[1]==7 && iv[2]==11 && iv[3]==-7,"index values and query guard");
    query(GL_FRONT,GL_COLOR_INDEXES,f); check(f[0]==0 && f[1]==1 && f[2]==1,"face isolation");
    ctx->drawing=true; scalar(GL_FRONT,GL_SHININESS,32); vector(GL_FRONT,GL_DIFFUSE,color); ctx->drawing=false; check(ctx->error==GL_NO_ERROR && ctx->front_material.shininess==32,"material legal within primitive");
    GLint copied[3]={2,4,8}; new_list(9,GL_COMPILE); vector(GL_FRONT,GL_COLOR_INDEXES,copied); end_list(); copied[0]=99; call_list(9); queryi(GL_FRONT,GL_COLOR_INDEXES,iv); check(iv[0]==2 && iv[1]==4 && iv[2]==8 && iv[3]==-7,"compiled input copied");
    push_attrib(GL_LIGHTING_BIT); vector(GL_FRONT,GL_COLOR_INDEXES,indexes); pop_attrib(); queryi(GL_FRONT,GL_COLOR_INDEXES,iv); check(iv[0]==2,"lighting stack restores indices");
    vector(GL_FRONT,GL_DIFFUSE,nullptr); check(ctx->error==GL_INVALID_VALUE,"null vector"); ctx->error=GL_NO_ERROR;
    vector(GL_FRONT_AND_BACK+1,GL_DIFFUSE,color); check(ctx->error==GL_INVALID_ENUM,"invalid face"); ctx->error=GL_NO_ERROR;
    vector(GL_FRONT,GL_TEXTURE_2D,color); check(ctx->error==GL_INVALID_ENUM,"invalid pname"); ctx->error=GL_NO_ERROR;
    current=nullptr; delete ctx; std::puts("material integer ordinals passed");
}
