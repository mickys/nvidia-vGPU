#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <climits>
#include "../src/um/osvgpu_gl_icd.cpp"
static void check(bool ok,const char *why){if(!ok){std::fprintf(stderr,"FAIL %s\n",why);std::exit(1);}}
static bool close_value(double a,double b){return std::abs(a-b)<2e-5;}
static double bernstein(const double *p,int stride,int order,int component,double t){
 double out=0,choose=1;const int n=order-1;
 for(int j=0;j<order;++j){if(j)choose=choose*(n-j+1)/j;out+=choose*std::pow(t,j)*std::pow(1-t,n-j)*p[j*stride+component];}return out;
}
int main(){
 auto *ctx=new Context(nullptr,1);ctx->list_space=new ListSpace;current=ctx;const auto &slots=dispatch().slots;
 auto define=reinterpret_cast<void(APIENTRY*)(GLenum,GLdouble,GLdouble,GLint,GLint,const GLdouble*)>(slots[220]);
 auto definef=reinterpret_cast<void(APIENTRY*)(GLenum,GLfloat,GLfloat,GLint,GLint,const GLfloat*)>(slots[221]);
 auto evald=reinterpret_cast<void(APIENTRY*)(GLdouble)>(slots[228]);
 auto evaldv=reinterpret_cast<void(APIENTRY*)(const GLdouble*)>(slots[229]);
 auto evalf=reinterpret_cast<void(APIENTRY*)(GLfloat)>(slots[230]);
 auto evalfv=reinterpret_cast<void(APIENTRY*)(const GLfloat*)>(slots[231]);
 auto query=reinterpret_cast<void(APIENTRY*)(GLenum,GLenum,GLdouble*)>(slots[266]);
 auto queryf=reinterpret_cast<void(APIENTRY*)(GLenum,GLenum,GLfloat*)>(slots[267]);
 auto queryi=reinterpret_cast<void(APIENTRY*)(GLenum,GLenum,GLint*)>(slots[268]);
 GLint max_order=0;get_state(GL_MAX_EVAL_ORDER,&max_order);check(max_order==8,"maximum evaluator order");
 for(unsigned n=0;n<9;++n){double d[5]={-9,-9,-9,-9,-9};query(GL_MAP1_COLOR_4+n,GL_DOMAIN,d);check(d[0]==0&&d[1]==1&&d[2]==-9,"default domain and arity");query(GL_MAP1_COLOR_4+n,GL_ORDER,d);check(d[0]==1,"default order");check(!*ctx->capability(GL_MAP1_COLOR_4+n),"default disabled");}
 double defaults[4];query(GL_MAP1_COLOR_4,GL_COEFF,defaults);check(defaults[0]==1&&defaults[3]==1,"default color map");query(GL_MAP1_NORMAL,GL_COEFF,defaults);check(defaults[0]==0&&defaults[2]==1,"default normal map");query(GL_MAP1_VERTEX_4,GL_COEFF,defaults);check(defaults[3]==1,"default homogeneous vertex");
 const GLenum targets[]={GL_MAP1_COLOR_4,GL_MAP1_INDEX,GL_MAP1_NORMAL,GL_MAP1_TEXTURE_COORD_1,GL_MAP1_TEXTURE_COORD_2,GL_MAP1_TEXTURE_COORD_3,GL_MAP1_TEXTURE_COORD_4,GL_MAP1_VERTEX_3,GL_MAP1_VERTEX_4};
 const unsigned dimensions[]={4,1,3,1,2,3,4,3,4};
 for(unsigned n=0;n<9;++n){const int stride=dimensions[n]+2;double dp[12];float fpall[12];for(unsigned j=0;j<12;++j)dp[j]=fpall[j]=float(j)*.125f;
  for(bool narrow:{false,true}){if(narrow)definef(targets[n],-2,3,stride,2,fpall);else define(targets[n],-2,3,stride,2,dp);double got[9];std::fill_n(got,9,-999.0);query(targets[n],GL_COEFF,got);for(unsigned j=0;j<2;++j)for(unsigned c=0;c<dimensions[n];++c)check(got[j*dimensions[n]+c]==dp[j*stride+c],"all nine target component counts and both source types");check(got[2*dimensions[n]]==-999,"all target query guards");}}
 evald(.5);check(ctx->vertex_count==0&&ctx->error==GL_NO_ERROR,"disabled maps emit nothing");
 set_capability<true>(GL_MAP1_VERTEX_3);
 for(int order=1;order<=8;++order){
  double points[8*5];for(int j=0;j<order;++j){points[j*5]=std::sin(j+1.0);points[j*5+1]=j*.1;points[j*5+2]=std::cos(j*.3);points[j*5+3]=999;points[j*5+4]=-999;}
  define(GL_MAP1_VERTEX_3,2,6,5,order,points);check(ctx->error==GL_NO_ERROR&&ctx->maps1[7].enabled,"definition preserves enable");
  double coeff[33];std::fill_n(coeff,33,-999.0);query(GL_MAP1_VERTEX_3,GL_COEFF,coeff);for(int j=0;j<order;++j)for(int c=0;c<3;++c)check(coeff[j*3+c]==points[j*5+c],"strided coefficients flattened correctly");check(coeff[order*3]==-999,"coefficient output guard");
  for(double t:{0.0,.125,.5,1.0,1.25}){ctx->drawing=true;ctx->primitive=GL_POINTS;ctx->vertex_count=0;evald(2+4*t);ctx->drawing=false;check(ctx->vertex_count==1,"one evaluated vertex");for(int c=0;c<3;++c)check(close_value(ctx->vertices[0].position[c],bernstein(points,5,order,c,t)),"Bernstein position oracle including extrapolation");}
 }
 float fp[]={0,0,0,2,4,6};definef(GL_MAP1_VERTEX_3,0,1,3,2,fp);fp[0]=99;double coeff[7]={};query(GL_MAP1_VERTEX_3,GL_COEFF,coeff);check(coeff[0]==0,"definition copies source immediately");
 for(int mode=0;mode<4;++mode){ctx->drawing=true;ctx->vertex_count=0;double du=.5;float fu=.5f;if(mode==0)evald(du);if(mode==1)evaldv(&du);if(mode==2)evalf(fu);if(mode==3)evalfv(&fu);ctx->drawing=false;check(ctx->vertex_count==1&&ctx->vertices[0].position[0]==1&&ctx->vertices[0].position[1]==2,"four typed evaluator ordinals");}
 const double extreme=std::numeric_limits<double>::max();
 const double endpoint_points[]={0,0,0,2,0,0};
 for(bool reverse:{false,true}){define(GL_MAP1_VERTEX_3,reverse?extreme:-extreme,reverse?-extreme:extreme,3,2,endpoint_points);ctx->drawing=true;ctx->vertex_count=0;evald(0);ctx->drawing=false;check(close_value(ctx->vertices[0].position[0],1),"overflow-safe domain midpoint");}
 const double pos4[]={2,4,6,2};define(GL_MAP1_VERTEX_4,0,1,4,1,pos4);set_capability<true>(GL_MAP1_VERTEX_4);ctx->drawing=true;ctx->vertex_count=0;evald(.2);ctx->drawing=false;check(ctx->vertices[0].position[0]==2&&ctx->vertices[0].position[3]==2,"vertex4 takes precedence without CPU perspective divide");set_capability<false>(GL_MAP1_VERTEX_4);
 const double color[]={1,0,0,1,0,0,1,1};define(GL_MAP1_COLOR_4,0,1,4,2,color);set_capability<true>(GL_MAP1_COLOR_4);
 const double normal[]={0,0,1,0,1,0};define(GL_MAP1_NORMAL,0,1,3,2,normal);set_capability<true>(GL_MAP1_NORMAL);
 const double uv1[]={9},uv4[]={2,3,4,5};define(GL_MAP1_TEXTURE_COORD_1,0,1,1,1,uv1);define(GL_MAP1_TEXTURE_COORD_4,0,1,4,1,uv4);set_capability<true>(GL_MAP1_TEXTURE_COORD_1);set_capability<true>(GL_MAP1_TEXTURE_COORD_4);
 GLfloat before_color[4],before_uv[4];memcpy(before_color,ctx->vertex_color,sizeof(before_color));memcpy(before_uv,ctx->uv,sizeof(before_uv));const auto before_normal=ctx->normal;const auto before_material=ctx->front_material;ctx->color_material=true;
 ctx->drawing=true;ctx->vertex_count=0;evald(.25);ctx->drawing=false;
 check(close_value(ctx->vertices[0].color[0],.75)&&close_value(ctx->vertices[0].color[2],.25),"evaluated per-vertex color");for(unsigned c=0;c<4;++c)check(ctx->vertices[0].uv[c]==uv4[c],"highest-dimension evaluated texture coordinate");
 check(!memcmp(before_color,ctx->vertex_color,sizeof(before_color))&&!memcmp(before_uv,ctx->uv,sizeof(before_uv))&&before_normal.x==ctx->normal.x&&before_normal.z==ctx->normal.z,"generated attributes do not alter current state");check(!memcmp(&before_material,&ctx->front_material,sizeof(before_material)),"color-material changes temporary");ctx->color_material=false;

 const double precise=.100000000000123;double list_points[]={0,0,0,4,0,0};
 new_list(61,GL_COMPILE);define(GL_MAP1_VERTEX_3,precise,precise+1,3,2,list_points);end_list();list_points[3]=99;
 call_list(61);double domain[3]={0,0,-7};query(GL_MAP1_VERTEX_3,GL_DOMAIN,domain);check(domain[0]==precise&&domain[1]==precise+1&&domain[2]==-7,"map list preserves domain precision");query(GL_MAP1_VERTEX_3,GL_COEFF,coeff);check(coeff[3]==4,"map list owns copied control points");
 new_list(62,GL_COMPILE);evald(precise+.25);end_list();auto *list=*find_list(62);check(list&&list->count==1&&list->commands[0].op==ListOp::eval1,"evaluation list stores one semantic command");
 const double newer[]={0,0,0,8,0,0};define(GL_MAP1_VERTEX_3,precise,precise+1,3,2,newer);ctx->drawing=true;ctx->vertex_count=0;call_list(62);ctx->drawing=false;check(close_value(ctx->vertices[0].position[0],2),"evaluation list uses maps current at replay time");
 new_list(63,GL_COMPILE_AND_EXECUTE);ctx->drawing=true;ctx->vertex_count=0;evald(precise+.5);ctx->drawing=false;end_list();list=*find_list(63);check(list->count==1&&ctx->vertex_count==1,"compile-and-execute avoids recording derived vertices or attributes");
 push_attrib(GL_EVAL_BIT);set_capability<false>(GL_MAP1_VERTEX_3);define(GL_MAP1_VERTEX_3,0,2,3,1,newer);pop_attrib();query(GL_MAP1_VERTEX_3,GL_ORDER,domain);check(domain[0]==1&&ctx->maps1[7].enabled,"evaluator group restores enables while preserving changed definition");
 push_attrib(GL_ENABLE_BIT);set_capability<false>(GL_MAP1_VERTEX_3);define(GL_MAP1_VERTEX_3,0,2,3,1,newer);pop_attrib();query(GL_MAP1_VERTEX_3,GL_ORDER,domain);check(domain[0]==1&&ctx->maps1[7].enabled,"enable group restores only enables");
 define(0xdead,0,1,3,1,newer);check(ctx->error==GL_INVALID_ENUM,"invalid definition target");ctx->error=GL_NO_ERROR;
 double guard[4]={-7,-7,-7,-7};query(GL_MAP1_VERTEX_3,0xdead,guard);check(ctx->error==GL_INVALID_ENUM&&guard[0]==-7,"bad query leaves output untouched");ctx->error=GL_NO_ERROR;
 for(int order:{0,9}){define(GL_MAP1_VERTEX_3,0,1,3,order,newer);check(ctx->error==GL_INVALID_VALUE,"invalid order");ctx->error=GL_NO_ERROR;}
 define(GL_MAP1_VERTEX_3,1,1,3,1,newer);check(ctx->error==GL_INVALID_VALUE,"equal domain rejected");ctx->error=GL_NO_ERROR;
 define(GL_MAP1_VERTEX_3,0,1,2,1,newer);check(ctx->error==GL_INVALID_VALUE,"short stride rejected");ctx->error=GL_NO_ERROR;
 define(GL_MAP1_VERTEX_3,0,1,3,1,nullptr);check(ctx->error==GL_INVALID_VALUE,"null control data rejected");ctx->error=GL_NO_ERROR;
 define(GL_MAP1_VERTEX_3,0,1,3,1,reinterpret_cast<const GLdouble*>(UINTPTR_MAX-7));check(ctx->error==GL_INVALID_VALUE,"address overflow rejected before read");ctx->error=GL_NO_ERROR;
 ctx->drawing=true;define(GL_MAP1_VERTEX_3,0,1,3,1,newer);check(ctx->error==GL_INVALID_OPERATION,"definition inside primitive rejected");ctx->error=GL_NO_ERROR;ctx->drawing=false;
 evaldv(nullptr);check(ctx->error==GL_INVALID_VALUE,"null evaluator vector");ctx->error=GL_NO_ERROR;
 query(GL_MAP1_VERTEX_3,GL_ORDER,domain);check(domain[0]==1,"failed definitions preserve map");
 GLfloat fv[4]={};GLint iv[4]={};const double fractional[]={1.25,2.6,-3.6};define(GL_MAP1_VERTEX_3,3,-2,3,1,fractional);queryf(GL_MAP1_VERTEX_3,GL_COEFF,fv);queryi(GL_MAP1_VERTEX_3,GL_COEFF,iv);check(fv[0]==1.25f&&iv[0]==1&&iv[1]==3&&iv[2]==-4,"float and integer query conversion");
 auto *other=new Context(nullptr,1);other->list_space=new ListSpace;current=other;get_state(GL_MAX_EVAL_ORDER,&max_order);check(max_order==8&&!other->maps1[7].enabled,"context state isolation");current=ctx;delete other;
 check(ctx->error==GL_NO_ERROR,"no unexpected GL error");current=nullptr;delete ctx;
 std::puts("PASS Map1 and four EvalCoord1 ordinals, Bernstein vertices, attributes, queries, lists and state");
}
