#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <climits>
#include <cfloat>
#include "../src/um/osvgpu_gl_icd.cpp"
static void check(bool ok,const char*why){if(!ok){std::fprintf(stderr,"FAIL %s\n",why);std::exit(1);}}
struct Snapshot { UINT count; GLenum primitive,error; std::array<Vertex,8> vertices; };
static Snapshot capture(bool mesh, GLenum mode, GLint first, GLint last) {
    current->error=GL_NO_ERROR;current->vertex_count=0;current->primitive=GL_POINTS;
    if(mesh) eval_mesh1(mode,first,last);
    else {
        begin(mode==GL_POINT?GL_POINTS:GL_LINE_STRIP);
        for(int64_t i=first;i<=static_cast<int64_t>(last);++i) {
            const auto &g=current->grid1;
            const double u=i==0?g.first:i==g.segments?g.last:
                g.first+(double(i)/g.segments)*(g.last-g.first);
            eval_coord1d(u);
        }
        end();
    }
    check(!current->drawing,"mesh closes its own primitive");
    Snapshot out{};out.count=current->vertex_count;out.primitive=current->primitive;out.error=current->error;
    check(out.count<=out.vertices.size(),"bounded oracle fixture");
    std::copy_n(current->vertices,out.count,out.vertices.begin());return out;
}
static void test_point_list_identity() {
    auto *previous = current;
    auto *ctx = new Context(nullptr, 1);
    ctx->list_space = new ListSpace;
    Drawable unavailable(nullptr, nullptr);
    ctx->drawable = &unavailable;
    current = ctx;
    const GLdouble points[] = {-1,0,0,1,0,0};
    map1<GLdouble>(GL_MAP1_VERTEX_3,0,1,3,2,points);
    ctx->maps1[7].enabled = true;
    constexpr GLuint name = 0x80000071u;
    new_list(name, GL_COMPILE_AND_EXECUTE);
    begin(GL_POINTS); eval_point1(0); end();
    // Submission is unavailable in this CPU fixture. Query while the list is
    // still being compiled, before EndList correctly resets GL_LIST_INDEX.
    ctx->error = GL_NO_ERROR;
    GLdouble index = 0;
    get_state(GL_LIST_INDEX, &index);
    check(index == static_cast<GLdouble>(name), "point preserves full high-bit list identity");
    end_list();
    const auto *list = *find_list(name);
    check(list && list->defined && list->count == 3, "high-bit list contains begin/point/end only");
    check(!*find_list(1), "high-bit list was not truncated to one");
    map_grid1d(1,.25,.75);
    call_list(name);
    check(ctx->vertex_count == 1 && ctx->vertices[0].position[0] == -.5f &&
          !ctx->compiling && !ctx->drawing, "high-bit point list replay uses current grid and restores flags");
    current = previous;
    delete ctx;
}

int main(){
 test_point_list_identity();
 auto *ctx=new Context(nullptr,1);ctx->list_space=new ListSpace;
 Drawable unavailable(nullptr,nullptr);ctx->drawable=&unavailable;current=ctx;
 // CPU assembly tests use the real invalid-window rejection path; no fake COM resources.
 auto point=reinterpret_cast<void(APIENTRY*)(GLint)>(dispatch().slots[237]);
 auto mesh=reinterpret_cast<void(APIENTRY*)(GLenum,GLint,GLint)>(dispatch().slots[236]);
 check(dispatch().slots[236]&&dispatch().slots[237],"both dispatch ordinals");
 const double high=std::numeric_limits<double>::max();
 check(eval_grid_coordinate({2,-high,high},1)==0,"opposite finite endpoints avoid overflow");
 check(eval_grid_coordinate({1,high,high},INT_MAX)==high,"equal endpoints with large index");
 const double adjacent=std::nextafter(1.0,2.0);
 check(eval_grid_coordinate({INT_MAX,1,adjacent},0)==1&&eval_grid_coordinate({INT_MAX,1,adjacent},INT_MAX)==adjacent,"exact grid endpoints");
 ctx->error=GL_NO_ERROR;point(-1);mesh(GL_POINT,-2,2);check(ctx->error==GL_NO_ERROR,"disabled vertex maps emit nothing");
 mesh(GL_FILL,0,1);check(ctx->error==GL_INVALID_ENUM,"1D fill rejected");ctx->error=GL_NO_ERROR;
 const double control[]={-1,0,0,1,0,0};map1<GLdouble>(GL_MAP1_VERTEX_3,0,1,3,2,control);ctx->maps1[7].enabled=true;
 map_grid1d(4,0,1);color4f(.25f,.5f,.75f,1);tex_coord2f(.125f,.875f);
 const auto normal=ctx->normal;GLfloat color[4],uv[4];std::copy_n(ctx->vertex_color,4,color);std::copy_n(ctx->uv,4,uv);
 for(GLenum mode:{GL_POINT,GL_LINE})for(auto range:{std::pair<GLint,GLint>{-1,1},{2,4},{5,6},{INT_MAX,INT_MAX},{3,2}}){
    auto want=capture(false,mode,range.first,range.second);auto got=capture(true,mode,range.first,range.second);
    check(want.count==got.count&&want.error==got.error,"standard expansion count/error equivalence");
    if(got.count)check(got.primitive==want.primitive,"point or line-strip topology");
    for(UINT i=0;i<got.count;++i)for(unsigned c=0;c<4;++c){check(got.vertices[i].position[c]==want.vertices[i].position[c],"grid evaluation vertex oracle");check(got.vertices[i].color[c]==want.vertices[i].color[c]&&got.vertices[i].uv[c]==want.vertices[i].uv[c],"attributes match reference");}
 }
 check(!std::memcmp(color,ctx->vertex_color,sizeof(color))&&!std::memcmp(uv,ctx->uv,sizeof(uv))&&!std::memcmp(&normal,&ctx->normal,sizeof(normal)),"current attributes preserved");
 ctx->error=GL_NO_ERROR;begin(GL_POINTS);point(-1);point(5);check(ctx->error==GL_NO_ERROR&&ctx->vertex_count==2&&ctx->vertices[0].position[0]==-1.5f&&ctx->vertices[1].position[0]==1.5f,"point indices extrapolate without clipping to grid");
 mesh(GL_POINT,0,1);check(ctx->error==GL_INVALID_OPERATION&&ctx->drawing&&ctx->vertex_count==2,"mesh rejects caller Begin/End without mutation");end();ctx->error=GL_NO_ERROR;
 ctx->vertex_count=0;new_list(7201,GL_COMPILE);mesh(GL_LINE,-1,2);end_list();check(ctx->error==GL_NO_ERROR&&ctx->vertex_count==0,"compile defers mesh");
 auto *list=*find_list(7201);check(list&&list->count==1&&list->commands[0].op==ListOp::eval_mesh1,"mesh records one semantic command");
 map_grid1d(2,.5,1.5);call_list(7201);check(ctx->vertex_count==4&&ctx->primitive==GL_LINE_STRIP&&ctx->vertices[0].position[0]==-1&&ctx->vertices[3].position[0]==2,"mesh replay uses current grid");
 ctx->error=GL_NO_ERROR;new_list(7202,GL_COMPILE_AND_EXECUTE);mesh(GL_POINT,0,1);end_list();list=*find_list(7202);check(list&&list->count==1&&ctx->vertex_count==2&&!ctx->compiling&&!ctx->drawing,"compile-and-execute records once and restores flags");
 ctx->error=GL_NO_ERROR;new_list(7203,GL_COMPILE);begin(GL_POINTS);point(0);end();end_list();list=*find_list(7203);check(list&&list->count==3,"point list owns semantic index only");map_grid1d(4,2,6);call_list(7203);check(ctx->vertex_count==1&&ctx->vertices[0].position[0]==3,"point replay uses current grid endpoint");
 current=nullptr;delete ctx;std::puts("PASS EvalPoint1/EvalMesh1 CPU assembly, grid extrapolation, topology, lists and state; backend pixel qualification remains open");
}
