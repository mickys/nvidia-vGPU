#include "../src/um/osvgpu_gl_icd.cpp"
#include <cstdio>
#include <cstdlib>

static void check(bool ok, const char *message)
{
    if (!ok) { std::fprintf(stderr, "selection: %s\n", message); std::exit(1); }
}

static void point(GLfloat x, GLfloat y, GLfloat z)
{
    current->primitive = GL_POINTS;
    current->vertex_count = 1;
    current->vertices[0] = {};
    current->vertices[0].position[0] = x;
    current->vertices[0].position[1] = y;
    current->vertices[0].position[2] = z;
    current->vertices[0].position[3] = 1;
    current->vertices[0].user_distance[0] = x;
    check(submit_vertex_batch(), "point batch submits");
    check(current->backend == nullptr, "selection never acquires a backend");
}

static void line(GLfloat ax, GLfloat ay, GLfloat az, GLfloat ad,
                 GLfloat bx, GLfloat by, GLfloat bz, GLfloat bd)
{
    current->primitive = GL_LINES;
    current->vertex_count = 2;
    const GLfloat p[2][4] = {{ax, ay, az, 1}, {bx, by, bz, 1}};
    for (unsigned i = 0; i < 2; ++i) {
        current->vertices[i] = {};
        std::copy_n(p[i], 4, current->vertices[i].position);
    }
    current->vertices[0].user_distance[0] = ad;
    current->vertices[1].user_distance[0] = bd;
    check(submit_vertex_batch(), "line batch submits");
}

static void setup(Context &context, GLuint *buffer, GLsizei capacity)
{
    current = &context;
    context.selection = {};
    context.error = GL_NO_ERROR;
    select_buffer(capacity, buffer);
    check(context.error == GL_NO_ERROR, "selection buffer setup");
    render_mode(GL_SELECT);
    check(context.error == GL_NO_ERROR && context.selection.mode == GL_SELECT, "selection mode setup");
    context.vertex_count = 0;
    context.cull = false;
    context.clip_plane_enabled[0] = false;
    context.depth_range = {0, 1};
}

int main()
{
    static_assert(OSVGPU_GL_SELECT_BUFFER == 195 && OSVGPU_GL_RENDER_MODE == 196 &&
                  OSVGPU_GL_INIT_NAMES == 197 && OSVGPU_GL_LOAD_NAME == 198 &&
                  OSVGPU_GL_POP_NAME == 200 && OSVGPU_GL_PUSH_NAME == 201);
    check(dispatch().slots[195] == surface_guarded_proc<select_buffer>() &&
          dispatch().slots[196] == surface_guarded_proc<render_mode>() &&
          dispatch().slots[197] == surface_guarded_proc<init_names>() &&
          dispatch().slots[198] == surface_guarded_proc<load_name>() &&
          dispatch().slots[200] == surface_guarded_proc<pop_name>() &&
          dispatch().slots[201] == surface_guarded_proc<push_name>(), "dispatch slots and ABI");
    Context context(nullptr, 0);
    context.list_space = new (std::nothrow) ListSpace;
    check(context.list_space != nullptr, "create CPU-only list space");
    GLuint buffer[32] = {}, guard = 0xdeadbeef;
    setup(context, buffer, 32);
    push_name(0x80000001u);
    point(0, 0, -0.5f);
    point(0, 0, 0.5f);
    check(render_mode(GL_RENDER) == 1, "same stack aggregates multiple primitives");
    check(buffer[0] == 1 && buffer[1] == 0x40000000u && buffer[2] == 0xbfffffffu &&
          buffer[3] == 0x80000001u && buffer[4] == 0, "exact depths and full-width name");

    setup(context, buffer, 32);
    push_name(10); point(0, 0, 0);
    load_name(11); point(0, 0, .5f);
    check(render_mode(GL_RENDER) == 2 && buffer[0] == 1 && buffer[3] == 10 &&
          buffer[4] == 1 && buffer[7] == 11, "load name flushes and replaces the top name");

    setup(context, buffer, 32);
    push_name(4); point(0, 0, 0);
    push_name(5); point(0, 0, .5f);
    pop_name(); point(0, 0, -.5f);
    check(render_mode(GL_RENDER) == 3, "stack changes flush pending hits");
    check(buffer[0] == 1 && buffer[3] == 4 && buffer[4] == 2 && buffer[7] == 4 &&
          buffer[8] == 5 && buffer[9] == 1 && buffer[12] == 4,
          "records snapshot names on hit groups");

    setup(context, buffer, 32);
    point(0, 0, 0);
    check(render_mode(GL_RENDER) == 1 && buffer[0] == 0 && buffer[1] == 0x80000000u,
          "empty name stack emits a hit");

    setup(context, buffer, 3);
    buffer[3] = guard;
    push_name(7); point(0, 0, 0);
    check(render_mode(GL_RENDER) == -1 && buffer[0] == 1 && buffer[1] == 0x80000000u &&
          buffer[2] == 0x80000000u && buffer[3] == guard, "partial overflow write preserves guard");

    setup(context, buffer, 32);
    push_name(9); point(0, 0, 0);
    context.depth_range = {1, 0};
    point(0, 0, .5f);
    check(render_mode(GL_RENDER) == 1 && buffer[1] == 0x40000000u && buffer[2] == 0x80000000u,
          "reversed depth range retains window-depth orientation");

    setup(context, buffer, 32);
    push_name(1); point(-.2f, 0, 0);
    context.clip_plane_enabled[0] = true;
    point(-.4f, 0, 0); point(.4f, 0, 0);
    check(render_mode(GL_RENDER) == 1, "user clip plane excludes outside point");

    setup(context, buffer, 32);
    check(render_mode(GL_SELECT) == 0, "select mode entry");
    check(render_mode(GL_FEEDBACK) == 0 && context.error == GL_INVALID_OPERATION &&
          context.selection.mode == GL_SELECT, "feedback has explicit unresolved gate and no mutation");
    context.error = GL_NO_ERROR;
    init_names(); load_name(1);
    check(context.error == GL_INVALID_OPERATION && context.selection.name_count == 0,
          "load on empty stack errors without mutation");
    context.error = GL_NO_ERROR;
    pop_name();
    check(context.error == GL_STACK_UNDERFLOW && context.selection.name_count == 0,
          "empty pop underflow");
    context.error = GL_NO_ERROR;
    for (unsigned i = 0; i < max_name_stack_depth; ++i) push_name(i);
    push_name(64);
    check(context.error == GL_STACK_OVERFLOW && context.selection.name_count == max_name_stack_depth,
          "full stack overflow");
    context.error = GL_NO_ERROR;
    select_buffer(1, buffer);
    check(context.error == GL_INVALID_OPERATION && context.selection.buffer == buffer &&
          context.selection.mode == GL_SELECT, "select buffer error leaves state unchanged");
    context.error = GL_NO_ERROR;
    check(render_mode(0xffffffffu) == 0 && context.error == GL_INVALID_ENUM &&
          context.selection.mode == GL_SELECT, "invalid render mode leaves mode unchanged");
    setup(context, buffer, 32);
    context.selection.mode = GL_RENDER;
    select_buffer(-1, buffer);
    check(context.error == GL_INVALID_VALUE && context.selection.buffer == buffer &&
          context.selection.capacity == 32, "negative select-buffer size leaves state unchanged");
    context.selection = {};
    context.error = GL_NO_ERROR;
    check(render_mode(GL_SELECT) == 0 && context.error == GL_INVALID_OPERATION &&
          context.selection.mode == GL_RENDER, "missing select buffer rejects transition without state mutation");

    setup(context, buffer, 32);
    begin_draw(GL_POINTS);
    push_name(5);
    check(context.error == GL_INVALID_OPERATION && context.selection.name_count == 0,
          "name manipulation inside begin/end is rejected without stack mutation");
    end_draw();

    setup(context, buffer, 32);
    push_name(3); point(0, 0, 2);
    check(render_mode(GL_RENDER) == 0, "clipped point does not hit");
    setup(context, buffer, 32);
    context.viewport_set = true; context.viewport_width = context.viewport_height = 100;
    raster_pos3f(0, 0, 0);
    check(render_mode(GL_RENDER) == 1 && buffer[0] == 0 && buffer[1] == 0x80000000u,
          "valid raster position creates a hit without backend work");
    setup(context, buffer, 32);
    push_name(3); line(-2, 0, 0, 1, 2, 0, 0, 1);
    check(render_mode(GL_RENDER) == 1 && buffer[1] == 0x80000000u && buffer[2] == 0x80000000u,
          "clipped line depth uses generated clip vertices");
    setup(context, buffer, 32);
    push_name(3); line(-2, 0, -1, 1, 2, 0, 1, 1);
    check(render_mode(GL_RENDER) == 1 && buffer[1] == 0x40000000u && buffer[2] == 0xbfffffffu,
          "homogeneous clipping interpolates line hit depths at both clip planes");

    setup(context, buffer, 32);
    context.clip_plane_enabled[0] = true;
    push_name(8);
    current->primitive = GL_TRIANGLES; current->vertex_count = 3;
    const GLfloat tri[3][4] = {{-.5f,0,-.5f,1},{.5f,-.5f,.5f,1},{.5f,.5f,.5f,1}};
    for (unsigned i=0;i<3;++i) {
        current->vertices[i] = {};
        std::copy_n(tri[i],4,current->vertices[i].position);
        current->vertices[i].user_distance[0]=tri[i][0];
    }
    check(submit_vertex_batch() && render_mode(GL_RENDER) == 1 &&
          buffer[1] == 0x80000000u && buffer[2] == 0xbfffffffu,
          "user-plane clipped polygon contributes generated and retained vertex depths");

    setup(context, buffer, 32);
    context.clip_plane_enabled[0] = true;
    push_name(8);
    line(-.5f,0,-.5f,-.5f, .5f,0,.5f,.5f);
    check(render_mode(GL_RENDER) == 1 && buffer[1] == 0x80000000u &&
          buffer[2] == 0xbfffffffu,
          "user-plane clipping interpolates line hit depth at the generated endpoint");

    setup(context, buffer, 32);
    push_name(4);
    current->primitive = GL_TRIANGLES; current->vertex_count = 3;
    const GLfloat clipped_tri[3][4] = {{-2,0,-.5f,1},{0,-.5f,.5f,1},{0,.5f,.5f,1}};
    for (unsigned i=0;i<3;++i) {
        current->vertices[i] = {};
        std::copy_n(clipped_tri[i],4,current->vertices[i].position);
    }
    check(submit_vertex_batch() && render_mode(GL_RENDER) == 1 &&
          buffer[1] == 0x80000000u && buffer[2] == 0xbfffffffu,
          "homogeneous polygon clipping includes generated edge depths");

    setup(context, buffer, 32);
    context.cull = true; context.cull_face = GL_BACK; context.front_face = GL_CCW;
    push_name(6);
    current->primitive = GL_TRIANGLES; current->vertex_count = 3;
    const GLfloat ccw[3][4] = {{-.5f,-.5f,0,1},{.5f,-.5f,0,1},{0,.5f,0,1}};
    for (unsigned i=0;i<3;++i) {
        current->vertices[i] = {};
        std::copy_n(ccw[i],4,current->vertices[i].position);
    }
    submit_vertex_batch();
    std::swap(current->vertices[1], current->vertices[2]);
    submit_vertex_batch();
    check(render_mode(GL_RENDER) == 1 && buffer[3] == 6,
          "selection applies face culling before polygon hit processing");

    GLuint polygon_records[3][4] = {};
    const GLenum polygon_modes[] = {GL_FILL, GL_LINE, GL_POINT};
    for (unsigned mode=0; mode<3; ++mode) {
        setup(context, buffer, 32);
        context.polygon_mode[0] = context.polygon_mode[1] = polygon_modes[mode];
        push_name(12);
        begin_draw(GL_POLYGON);
        emit_vertex(-.5f,-.5f,-.5f,1); emit_vertex(.5f,-.5f,.5f,1); emit_vertex(0,.5f,.5f,1);
        end_draw();
        check(render_mode(GL_RENDER) == 1 && buffer[0] == 1 && buffer[3] == 12,
              "polygon mode produces a hit record");
        std::copy_n(buffer,4,polygon_records[mode]);
    }
    check(std::equal(polygon_records[0],polygon_records[0]+4,polygon_records[1]) &&
          std::equal(polygon_records[0],polygon_records[0]+4,polygon_records[2]),
          "selection record is independent of fill, line, or point polygon mode");

    setup(context, buffer, 32);
    context.selection.mode = GL_RENDER;
    init_names(); load_name(1); push_name(2); pop_name();
    check(context.error == GL_NO_ERROR && context.selection.name_count == 0,
          "name commands outside selection are ignored");

    setup(context, buffer, 32);
    GLint query = -1;
    get_state(GL_RENDER_MODE, &query);
    check(query == GL_SELECT, "render-mode query");
    get_state(GL_NAME_STACK_DEPTH, &query);
    check(query == 0, "name depth query");
    get_state(GL_MAX_NAME_STACK_DEPTH, &query);
    check(query == 64, "name stack limit query");
    get_state(GL_SELECTION_BUFFER_SIZE, &query);
    check(query == 32, "selection buffer size query");
    GLvoid *pointer = nullptr;
    get_pointerv(GL_SELECTION_BUFFER_POINTER, &pointer);
    check(pointer == buffer, "selection buffer pointer query");
    GLuint replacement_buffer[8] = {};
    context.compiling = 1;
    check(render_mode(GL_RENDER) == 0 && context.selection.mode == GL_RENDER,
          "render-mode exit is immediate during list compilation");
    select_buffer(8, replacement_buffer);
    check(context.selection.buffer == replacement_buffer, "selection buffer is immediate during list compilation");
    check(render_mode(GL_SELECT) == 0 && context.selection.mode == GL_SELECT,
          "render-mode entry is immediate during list compilation");
    context.compiling = 0;
    setup(context, buffer, 32);

    context.compiling = 1;
    context.compile_execute = false;
    push_name(99);
    check(context.selection.name_count == 0 && context.pending_list.count == 1,
          "compile-only records name command without executing");
    context.compiling = 0;
    setup(context, buffer, 32);
    context.compiling = 1;
    context.compile_execute = true;
    push_name(123);
    check(context.selection.name_count == 1 && context.selection.names[0] == 123 &&
          context.pending_list.count == 2, "compile-and-execute applies name command immediately");
    context.compiling = 0;
    context.compile_execute = false;

    delete[] context.pending_list.commands;
    context.pending_list.commands = nullptr;
    context.pending_list.count = context.pending_list.capacity = context.pending_list.payload_bytes = 0;
    setup(context, buffer, 32);
    check(render_mode(GL_RENDER) == 0, "leave selection before compiling list");
    GLuint list_buffer[32] = {};
    new_list(44, GL_COMPILE);
    select_buffer(32, list_buffer);
    check(context.selection.buffer == list_buffer, "SelectBuffer executes immediately while compiling a list");
    check(render_mode(GL_SELECT) == 0 && context.selection.mode == GL_SELECT,
          "RenderMode executes immediately while compiling a list");
    push_name(0x8000002au);
    begin(GL_POINTS); vertex4f(0,0,0,1); end();
    check(context.pending_list.count == 4,
          "non-listable mode and buffer commands are absent from the compiled command stream");
    end_list();
    check(context.selection.name_count == 0 && !context.selection.hit &&
          context.pending_list.count == 0 && context.selection.mode == GL_SELECT,
          "compiled list records only name and geometry work after immediate mode commands");
    call_list(44);
    check(context.selection.name_count == 1 && context.selection.names[0] == 0x8000002au &&
          context.selection.hit, "replayed list applies name and primitive commands in selection mode");
    check(render_mode(GL_RENDER) == 1 && list_buffer[3] == 0x8000002au,
          "replayed list hit record contains execution-time selection name");

    setup(context, buffer, 32);
    new_list(45, GL_COMPILE_AND_EXECUTE);
    push_name(17);
    begin(GL_POINTS); vertex4f(0,0,.5f,1); end();
    end_list();
    check(context.selection.name_count == 1 && context.selection.names[0] == 17 && context.selection.hit,
          "compile-and-execute list mutates current selection immediately");
    check(render_mode(GL_RENDER) == 1 && buffer[3] == 17 && buffer[1] == 0xbfffffffu,
          "compile-and-execute list records its immediate primitive depth");

    GLuint guarded[8] = {0xaabbccddu,0,0,0,0,0,0,0x11223344u};
    setup(context, &guarded[1], 4);
    push_name(1); point(0,0,0);
    check(render_mode(GL_RENDER) == 1 && guarded[1] == 1 && guarded[4] == 1 &&
          guarded[0] == 0xaabbccddu && guarded[5] == 0 && guarded[7] == 0x11223344u,
          "exact-fit record writes four values and preserves both guards");
    for (GLsizei capacity=0; capacity<4; ++capacity) {
        std::fill(std::begin(guarded),std::end(guarded),0u);
        guarded[0]=0xaabbccddu; guarded[7]=0x11223344u;
        setup(context, &guarded[1], capacity);
        push_name(7); point(0,0,0);
        const GLuint prefix[] = {1,0x80000000u,0x80000000u,7};
        check(render_mode(GL_RENDER) == -1 &&
              std::equal(prefix,prefix+capacity,&guarded[1]) &&
              guarded[0] == 0xaabbccddu && guarded[7] == 0x11223344u,
              "undersized buffer writes only its exact hit-record prefix");
    }
    setup(context, &guarded[1], 4);
    push_name(1); point(0,0,0); push_name(2); point(0,0,.5f);
    check(render_mode(GL_RENDER) == -1 && guarded[4] == 1 && guarded[5] == 0 &&
          guarded[0] == 0xaabbccddu && guarded[7] == 0x11223344u,
          "overflow after exact first record never writes beyond buffer capacity");
    setup(context, &guarded[1], 5);
    push_name(1); point(0,0,0); push_name(2); point(0,0,.5f);
    const GLint partial_result = render_mode(GL_RENDER);
    check(partial_result == -1 && guarded[5] == 2 && guarded[6] == 0 &&
          guarded[0] == 0xaabbccddu && guarded[7] == 0x11223344u,
          "partial second record writes its name count to the remaining cell and preserves guards");
    context.selection = {}; context.error = GL_NO_ERROR;
    check(render_mode(GL_SELECT)==0 && context.error==GL_INVALID_OPERATION && context.selection.mode==GL_RENDER,
          "selection mode requires a prior buffer registration");
    context.error=GL_NO_ERROR;select_buffer(-1,nullptr);
    check(context.error==GL_INVALID_VALUE,"negative null buffer rejected");context.error=GL_NO_ERROR;
    check(render_mode(GL_SELECT)==0 && context.error==GL_INVALID_OPERATION,"failed buffer registration cannot enable selection");
    context.error=GL_NO_ERROR;select_buffer(0,nullptr);
    GLint capacity=-1;get_state<GLint>(GL_SELECTION_BUFFER_SIZE,&capacity);pointer=reinterpret_cast<void*>(uintptr_t(1));get_pointerv(GL_SELECTION_BUFFER_POINTER,&pointer);
    check(context.error==GL_NO_ERROR && capacity==0 && pointer==nullptr,"zero null buffer is registered and queryable");
    check(render_mode(GL_SELECT)==0 && context.error==GL_NO_ERROR && context.selection.mode==GL_SELECT,
          "zero null buffer permits selection mode");
    point(0,0,0);check(render_mode(GL_RENDER)==-1 && context.error==GL_NO_ERROR,"zero null buffer hit overflows without dereference");
    check(render_mode(GL_SELECT)==0 && context.error==GL_NO_ERROR,"zero buffer registration persists across mode transitions");
    check(render_mode(GL_RENDER)==0 && context.error==GL_NO_ERROR,"zero buffer without hits returns zero");
    const GLfloat crossing[3][4]={{.382074934f,-1.83143131f,0,-.401953513f},
        {.696766551f,1.44577766f,0,.192467304f},{.565849075f,.846601384f,0,.853316759f}};
    for(bool reverse:{false,true})for(GLenum front:{GL_CCW,GL_CW})for(GLenum face:{GL_BACK,GL_FRONT,GL_FRONT_AND_BACK}){
        setup(context,buffer,32);context.front_face=front;context.cull_face=face;context.cull=true;
        Vertex polygon[3]={};for(unsigned i=0;i<3;++i)std::copy_n(crossing[reverse?2-i:i],4,polygon[i].position);
        selection_polygon(polygon,3);const GLint hit=render_mode(GL_RENDER);
        const bool facing=(!reverse)==(front==GL_CCW);
        const GLint expected=face==GL_FRONT_AND_BACK?0:face==GL_BACK?GLint(facing):GLint(!facing);
        check(hit==expected&&context.error==GL_NO_ERROR,"cross-eye polygon facing uses clipped geometry");
    }
    setup(context,buffer,32);Vertex crossingVertices[3]={};for(unsigned i=0;i<3;++i)std::copy_n(crossing[i],4,crossingVertices[i].position);
    selection_polygon(crossingVertices,3);check(render_mode(GL_RENDER)==1&&context.error==GL_NO_ERROR,"cross-eye polygon unclipped-facing negative control remains visible");
    std::puts("PASS selection hit records, stack semantics, clipping, overflow, depth orientation, and no backend");
}
