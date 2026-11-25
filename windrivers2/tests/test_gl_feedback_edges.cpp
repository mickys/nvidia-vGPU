#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "../src/um/osvgpu_gl_icd.cpp"
static void check(bool value,const char *why){if(!value){std::fprintf(stderr,"FAIL %s GL=0x%x\n",why,current?current->error:0);std::exit(1);}}
static void reset(Context &c){
 current=&c;c.selection={};c.feedback={};c.error=GL_NO_ERROR;c.vertex_count=0;c.polygon_count=0;c.drawing=false;c.cull=false;
 c.modelview.top=c.projection.top=c.texture_matrix.top=identity_matrix;
 std::fill_n(c.clip_plane_enabled,user_clip_planes,false);c.depth_range={0,1};viewport(10,20,100,80);
}
static void raster_case(Context &c){
 reset(c);GLfloat out[32]={};feedback_buffer(32,GL_2D,out);render_mode(GL_FEEDBACK);raster_position(0,0,0,1);pixel_zoom(3,-2);
 GLfloat before[4]={},after[4]={};get_state<GLfloat>(GL_CURRENT_RASTER_POSITION,before);
 draw_pixels(2,3,GL_RGBA,GL_UNSIGNED_BYTE,nullptr);get_state<GLfloat>(GL_CURRENT_RASTER_POSITION,after);
 check(std::equal(before,before+4,after),"DrawPixels must preserve raster position");
 copy_pixels(4,5,2,3,GL_COLOR);get_state<GLfloat>(GL_CURRENT_RASTER_POSITION,after);
 check(std::equal(before,before+4,after),"CopyPixels must preserve raster position");
 const GLubyte bit=0x80;BitmapView view{&bit,1,0,0,false};const GLfloat placement[4]={0,0,2,3};draw_bitmap(1,1,placement,view);
 get_state<GLfloat>(GL_CURRENT_RASTER_POSITION,after);
 check(after[0]==before[0]+2 && after[1]==before[1]+3 && after[2]==before[2] && after[3]==before[3],"only Bitmap applies explicit raster movement");
 check(render_mode(GL_RENDER)==9 && c.error==GL_NO_ERROR,"three 2D raster tokens have exact count");
 check(out[0]==GL_DRAW_PIXEL_TOKEN && out[3]==GL_COPY_PIXEL_TOKEN && out[6]==GL_BITMAP_TOKEN,"ordered raster token types");
 for(unsigned i=0;i<3;++i){check(out[3*i+1]==60 && out[3*i+2]==60,"all raster tokens use unchanged origin before bitmap move");}
}
static void pixel_mode_contract(Context &c){
 static_assert(OSVGPU_GL_DRAW_PIXELS==257 && OSVGPU_GL_COPY_PIXELS==255,"pixel ICD ordinals");
 const auto public_draw=reinterpret_cast<decltype(&draw_pixels)>(dispatch().slots[OSVGPU_GL_DRAW_PIXELS]);
 const auto public_copy=reinterpret_cast<decltype(&copy_pixels)>(dispatch().slots[OSVGPU_GL_COPY_PIXELS]);
 check(public_draw&&public_copy,"pixel entrypoints are installed at ABI ordinals");
 reset(c);GLubyte source[4]={9,8,7,6};
 // RasterPos is the only selection hit. Pixel commands never initialize or touch a backend.
 GLuint hits[16]={};select_buffer(16,hits);render_mode(GL_SELECT);raster_position(0,0,0,1);
 public_draw(1,1,GL_RGBA,GL_UNSIGNED_BYTE,source);public_copy(0,0,1,1,GL_COLOR);
 check(c.backend==nullptr&&c.drawable==nullptr,"selection pixel commands bypass backend setup");
 check(render_mode(GL_RENDER)==1&&hits[0]==0,"selection records the RasterPos hit once");
 reset(c);GLfloat out[32]={};feedback_buffer(32,GL_2D,out);render_mode(GL_FEEDBACK);
 raster_position(0,0,0,1);public_draw(1,1,GL_RGBA,GL_UNSIGNED_BYTE,source);public_copy(0,0,1,1,GL_COLOR);
 check(c.backend==nullptr&&c.drawable==nullptr,"feedback pixel commands bypass backend setup");
 check(render_mode(GL_RENDER)==6&&out[0]==GL_DRAW_PIXEL_TOKEN&&out[3]==GL_COPY_PIXEL_TOKEN,"feedback emits one correctly typed token per pixel operation");
 // Every GL 1.1 feedback type carries its specified raster payload length and token.
 const GLenum types[]={GL_2D,GL_3D,GL_3D_COLOR,GL_3D_COLOR_TEXTURE,GL_4D_COLOR_TEXTURE};
 const GLint payloads[]={2,3,7,11,12};
 for(unsigned i=0;i<5;++i){reset(c);GLfloat typed[32]={};feedback_buffer(32,types[i],typed);render_mode(GL_FEEDBACK);raster_position(0,0,0,1);c.raster_position.color[0]=.1f;c.raster_position.color[1]=.2f;c.raster_position.color[2]=.3f;c.raster_position.color[3]=.4f;c.raster_position.uv[0]=.5f;c.raster_position.uv[1]=.6f;c.raster_position.uv[2]=.7f;c.raster_position.uv[3]=.8f;public_draw(1,1,GL_RGBA,GL_UNSIGNED_BYTE,source);public_copy(0,0,1,1,GL_COLOR);const GLint stride=payloads[i]+1;check(render_mode(GL_RENDER)==2*stride,"feedback raster tokens have type-specific payload length");check(typed[0]==GL_DRAW_PIXEL_TOKEN&&typed[stride]==GL_COPY_PIXEL_TOKEN,"feedback payload types retain command order");}
 // Invalid raster positions produce no token, and feedback never advances raster position.
 reset(c);GLfloat tiny[2]={};feedback_buffer(2,GL_2D,tiny);render_mode(GL_FEEDBACK);
 c.raster_position.valid=false;public_draw(1,1,GL_RGBA,GL_UNSIGNED_BYTE,source);public_copy(0,0,1,1,GL_COLOR);
 check(render_mode(GL_RENDER)==0,"invalid raster position emits no pixel token");
 reset(c);feedback_buffer(2,GL_2D,tiny);render_mode(GL_FEEDBACK);raster_position(0,0,0,1);
 public_draw(1,1,GL_RGBA,GL_UNSIGNED_BYTE,source);check(render_mode(GL_RENDER)==-1,"feedback pixel token overflow is reported");
 // A compiled DrawPixels owns client bytes; mode is selected at list execution.
 reset(c);gen_lists(1);new_list(77,GL_COMPILE);public_draw(1,1,GL_RGBA,GL_UNSIGNED_BYTE,source);public_copy(0,0,1,1,GL_COLOR);end_list();
 source[0]=99;
 GLfloat list_feedback[16]={};feedback_buffer(16,GL_2D,list_feedback);render_mode(GL_FEEDBACK);raster_position(0,0,0,1);replay_list(77);
 check(render_mode(GL_RENDER)==6&&list_feedback[0]==GL_DRAW_PIXEL_TOKEN&&list_feedback[3]==GL_COPY_PIXEL_TOKEN,"list pixel modes are evaluated at execution");
 delete_lists(77,1);check(c.backend==nullptr&&c.drawable==nullptr,"all pixel mode paths retain backend-free behavior");
}
static void long_loop(bool closing_visible){
 begin(GL_LINE_LOOP);
 vertex2f(-2,closing_visible?0:-2);
 for(UINT i=1;i<max_vertices-2;++i){vertex2f(closing_visible?-2:2,closing_visible?2:-2);}
 vertex2f(2,2);vertex2f(closing_visible?2:-2,closing_visible?0:2);end();
 check(current->error==GL_NO_ERROR,"batched loop accepted without backend");
}
static void feedback_loops(Context &c){
 for(bool closing_visible:{false,true}){
  reset(c);GLfloat out[32]={};feedback_buffer(32,GL_2D,out);render_mode(GL_FEEDBACK);long_loop(closing_visible);const GLint count=render_mode(GL_RENDER);
  if(!closing_visible){check(count==0,"feedback loop batch must not emit premature closing edge");}
  else{
   check(count==5,"feedback loop closes once across final global endpoints");
   check(out[0]==GL_LINE_TOKEN && out[1]==110 && out[2]==60 && out[3]==10 && out[4]==60,"feedback loop final closure uses true global start");
  }
 }
}
static void selection_loops(Context &c){
 for(bool closing_visible:{false,true}){
  reset(c);GLuint out[32]={};select_buffer(32,out);render_mode(GL_SELECT);long_loop(closing_visible);const GLint count=render_mode(GL_RENDER);
  if(!closing_visible){check(count==0,"selection loop batch must not hit a premature closing edge");}
  else{check(count==1 && out[0]==0 && out[1]==0x80000000u && out[2]==0x80000000u,"selection loop final global closure is a hit");}
 }
}
int main(int argc,char **argv){
 auto *c=new Context(nullptr,0);c->list_space=new ListSpace;
 if(argc==1 || std::strcmp(argv[1],"raster")==0){raster_case(*c);}
 if(argc==1 || std::strcmp(argv[1],"feedback")==0){feedback_loops(*c);pixel_mode_contract(*c);}
 if(argc==1 || std::strcmp(argv[1],"selection")==0){selection_loops(*c);}
 check(c->backend==nullptr,"feedback and selection edge cases never acquire a backend");current=nullptr;delete c;
 std::puts("PASS raster preservation and selection/feedback loop closure across internal batches. CPU/Wine only.");
}
