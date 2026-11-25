#include <cstdio>
#include <cstdlib>
#include <climits>
#include "../src/um/osvgpu_gl_icd.cpp"
static void check(bool ok, const char *why) { if (!ok) { std::fprintf(stderr, "FAIL %s\n", why); std::exit(1); } }
int main() {
    auto *ctx = new Context(nullptr, 1); ctx->list_space = new ListSpace; current = ctx;
    const auto &slots = dispatch().slots;
    auto one_d = reinterpret_cast<void (APIENTRY *)(GLint, GLdouble, GLdouble)>(slots[224]);
    auto one_f = reinterpret_cast<void (APIENTRY *)(GLint, GLfloat, GLfloat)>(slots[225]);
    auto two_d = reinterpret_cast<void (APIENTRY *)(GLint, GLdouble, GLdouble, GLint, GLdouble, GLdouble)>(slots[226]);
    auto two_f = reinterpret_cast<void (APIENTRY *)(GLint, GLfloat, GLfloat, GLint, GLfloat, GLfloat)>(slots[227]);
    auto query = reinterpret_cast<void (APIENTRY *)(GLenum, GLdouble *)>(slots[OSVGPU_GL_GET_DOUBLEV]);
    GLdouble d[5] = {-9,-9,-9,-9,-9}; GLint i[3] = {-9,-9,-9}; GLboolean b[3] = {9,9,9};
    query(GL_MAP1_GRID_DOMAIN, d); check(d[0]==0 && d[1]==1 && d[2]==-9,"1D default domain arity");
    query(GL_MAP2_GRID_DOMAIN, d); check(d[0]==0 && d[1]==1 && d[2]==0 && d[3]==1 && d[4]==-9,"2D defaults");
    get_state(GL_MAP1_GRID_SEGMENTS, i); check(i[0]==1 && i[1]==-9,"1D segment default");
    get_state(GL_MAP2_GRID_SEGMENTS, i); check(i[0]==1 && i[1]==1 && i[2]==-9,"2D segment defaults");
    const double precise = 0.100000000000123;
    one_d(INT_MAX,precise,precise+1e-12); query(GL_MAP1_GRID_DOMAIN,d);
    check(d[0]==precise && d[1]==precise+1e-12,"double domain precision");
    get_state(GL_MAP1_GRID_SEGMENTS,i); check(i[0]==INT_MAX,"large legal segment count");
    one_f(7,-2.5f,4.25f); query(GL_MAP1_GRID_DOMAIN,d); check(d[0]==-2.5 && d[1]==4.25,"float dispatch conversion");
    two_d(8,5,2,9,-3,6); query(GL_MAP2_GRID_DOMAIN,d); check(d[0]==5 && d[1]==2 && d[2]==-3 && d[3]==6,"2D reverse domain");
    get_state(GL_MAP1_GRID_SEGMENTS,i); check(i[0]==7,"1D isolated from 2D");
    two_f(3,-4.5f,1.25f,4,9.5f,9.5f); query(GL_MAP2_GRID_DOMAIN,d);
    check(d[0]==-4.5 && d[1]==1.25 && d[2]==9.5 && d[3]==9.5,"float 2D and equal endpoints legal");
    for (int invalid : {0,-1,INT_MIN}) { one_d(invalid,10,20); check(ctx->error==GL_INVALID_VALUE,"invalid 1D count"); ctx->error=GL_NO_ERROR; }
    query(GL_MAP1_GRID_DOMAIN,d); check(d[0]==-2.5 && d[1]==4.25,"failed 1D preserves domain");
    two_d(5,100,200,0,300,400); check(ctx->error==GL_INVALID_VALUE,"invalid v count"); ctx->error=GL_NO_ERROR;
    two_d(0,100,200,5,300,400); check(ctx->error==GL_INVALID_VALUE,"invalid u count"); ctx->error=GL_NO_ERROR;
    get_state(GL_MAP2_GRID_SEGMENTS,i); check(i[0]==3 && i[1]==4,"2D count failure atomic");
    query(GL_MAP2_GRID_DOMAIN,d); check(d[0]==-4.5 && d[3]==9.5,"2D domain failure atomic");
    ctx->drawing=true; one_f(5,1,2); check(ctx->error==GL_INVALID_OPERATION,"1D Begin/End rejection"); ctx->error=GL_NO_ERROR;
    two_f(5,1,2,6,3,4); check(ctx->error==GL_INVALID_OPERATION,"2D Begin/End rejection"); ctx->error=GL_NO_ERROR; ctx->drawing=false;
    one_d(7,0,2.6); get_state(GL_MAP1_GRID_DOMAIN,i); check(i[0]==0 && i[1]==3,"integer nearest domain query");
    get_state(GL_MAP1_GRID_DOMAIN,b); check(b[0]==GL_FALSE && b[1]==GL_TRUE && b[2]==9,"boolean query and arity");
    new_list(41,GL_COMPILE); one_d(11,precise,precise+1e-12); two_f(12,1,2,13,3,4); end_list();
    get_state(GL_MAP1_GRID_SEGMENTS,i); check(i[0]==7,"compile defers state update"); call_list(41);
    query(GL_MAP1_GRID_DOMAIN,d); check(d[0]==precise && d[1]==precise+1e-12,"list retains double precision");
    get_state(GL_MAP2_GRID_SEGMENTS,i); check(i[0]==12 && i[1]==13,"list replays 2D segments");
    new_list(42,GL_COMPILE_AND_EXECUTE); one_f(14,4,6); end_list(); get_state(GL_MAP1_GRID_SEGMENTS,i); check(i[0]==14,"compile-and-execute updates");
    one_d(2,0,1); call_list(42); get_state(GL_MAP1_GRID_SEGMENTS,i); check(i[0]==14,"compile-and-execute retained command");
    push_attrib(GL_EVAL_BIT); one_d(22,22,23); two_d(24,24,25,26,26,27); pop_attrib();
    get_state(GL_MAP1_GRID_SEGMENTS,i); check(i[0]==14,"EVAL bit restores 1D"); get_state(GL_MAP2_GRID_SEGMENTS,i); check(i[0]==12 && i[1]==13,"EVAL bit restores 2D");
    push_attrib(GL_CURRENT_BIT); one_d(31,8,9); pop_attrib(); get_state(GL_MAP1_GRID_SEGMENTS,i); check(i[0]==31,"unrelated attribute group does not restore grid");
    push_attrib(GL_ALL_ATTRIB_BITS); one_d(33,33,34); pop_attrib(); get_state(GL_MAP1_GRID_SEGMENTS,i); check(i[0]==31,"ALL restores grid");
    auto *other = new Context(nullptr,1); other->list_space = new ListSpace; current=other; get_state(GL_MAP1_GRID_SEGMENTS,i); check(i[0]==1,"per-context initial state"); current=ctx; delete other;
    query(GL_MAP1_GRID_DOMAIN,nullptr); check(ctx->error==GL_INVALID_VALUE,"null query"); ctx->error=GL_NO_ERROR;
    check(ctx->error==GL_NO_ERROR,"no unexpected error"); current=nullptr; delete ctx;
    std::puts("PASS four MapGrid ordinals, queries, validation, lists and evaluator attribute state");
}
