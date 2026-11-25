#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "../src/um/osvgpu_gl_icd.cpp"
static void check(bool ok,const char *why){if(!ok){std::fprintf(stderr,"FAIL %s\n",why);std::exit(1);}}
static bool close_enough(double a,double b,double e=1e-6){return std::abs(a-b)<e;}
int main(){
 for(int n=1;n<=8;++n)for(int m=1;m<=8;++m){EvaluatorMap2 map;map.uorder=n;map.vorder=m;
  for(int i=0;i<n;++i)for(int j=0;j<m;++j){map.coefficients[i][j][0]=i;map.coefficients[i][j][1]=j;map.coefficients[i][j][2]=i*j;map.coefficients[i][j][3]=1;}
  for(double u:{-.25,0.,.3,1.,1.25})for(double v:{-.5,0.,.7,1.,1.5}){double out[4]={};evaluate_map2(map,4,u,v,out);
   check(close_enough(out[0],(n-1)*u)&&close_enough(out[1],(m-1)*v)&&close_enough(out[2],(n-1)*(m-1)*u*v)&&close_enough(out[3],1),"all orders tensor polynomial and extrapolation");
   auto normal=map2_auto_normal(map,3,u,v);
   if(n==1||m==1)check(normal.x==0&&normal.y==0&&normal.z==0,"degenerate surface normal");
   else{double x=-(m-1)*v,y=-(n-1)*u,len=std::hypot(x,y,1.);check(close_enough(normal.x,x/len)&&close_enough(normal.y,y/len)&&close_enough(normal.z,1/len),"analytic bilinear normal");}
  }
 }
 EvaluatorMap2 rational;rational.uorder=3;rational.vorder=2;const double q=std::sqrt(.5);const double controls[3][3]={{1,0,1},{q,q,q},{0,1,1}};
 for(int i=0;i<3;++i)for(int j=0;j<2;++j){rational.coefficients[i][j][0]=controls[i][0];rational.coefficients[i][j][1]=controls[i][1];rational.coefficients[i][j][2]=j*controls[i][2];rational.coefficients[i][j][3]=controls[i][2];}
 double h[4];evaluate_map2(rational,4,.5,.25,h);check(close_enough(h[0],.25+.5*q)&&close_enough(h[3],.5+.5*q)&&close_enough(h[0]/h[3],q)&&close_enough(h[2]/h[3],.25),"rational homogeneous and Euclidean oracle");
 auto norm=map2_auto_normal(rational,4,.5,.25);check(close_enough(norm.x,q)&&close_enough(norm.y,q)&&close_enough(norm.z,0),"normalized rational analytic normal");
 rational.ufirst=4;rational.ulast=2;norm=map2_auto_normal(rational,4,3,.25);check(close_enough(norm.x,-q)&&close_enough(norm.y,-q),"reversed domain normal orientation");rational.ufirst=0;rational.ulast=1;
 auto *ctx=new Context(nullptr,1);ctx->list_space=new ListSpace;current=ctx;
 auto d=reinterpret_cast<void(APIENTRY*)(GLdouble,GLdouble)>(dispatch().slots[232]);
 auto dv=reinterpret_cast<void(APIENTRY*)(const GLdouble*)>(dispatch().slots[233]);
 auto f=reinterpret_cast<void(APIENTRY*)(GLfloat,GLfloat)>(dispatch().slots[234]);
 auto fv=reinterpret_cast<void(APIENTRY*)(const GLfloat*)>(dispatch().slots[235]);
 d(.5,.25);check(ctx->vertex_count==0&&ctx->error==GL_NO_ERROR,"disabled maps no vertex");ctx->maps2[8]=rational;ctx->maps2[8].enabled=true;
 d(.5,.25);check(ctx->error==GL_INVALID_OPERATION,"enabled vertex outside Begin");ctx->error=GL_NO_ERROR;
 set_capability<true>(GL_AUTO_NORMAL);GLboolean enabled=0;get_state(GL_AUTO_NORMAL,&enabled);check(enabled==GL_TRUE,"AUTO_NORMAL enable query");
 push_attrib(GL_EVAL_BIT);set_capability<false>(GL_AUTO_NORMAL);pop_attrib();check(ctx->auto_normal,"EVAL_BIT saves AUTO_NORMAL");
 push_attrib(GL_ENABLE_BIT);set_capability<false>(GL_AUTO_NORMAL);pop_attrib();check(ctx->auto_normal,"ENABLE_BIT saves AUTO_NORMAL");
 const auto saved=ctx->normal;GLfloat colors[4],uv[4];memcpy(colors,ctx->vertex_color,sizeof(colors));memcpy(uv,ctx->uv,sizeof(uv));
 begin(GL_POINTS);d(.5,.25);const GLdouble dp[]={.5,.25};const GLfloat fp[]={.5f,.25f};dv(dp);f(.5f,.25f);fv(fp);
 check(ctx->vertex_count==4&&close_enough(ctx->vertices[0].position[0],h[0])&&close_enough(ctx->vertices[0].position[3],h[3]),"all four entries emit homogeneous vertex");
 check(!std::memcmp(&ctx->normal,&saved,sizeof(saved))&&!std::memcmp(colors,ctx->vertex_color,sizeof(colors))&&!std::memcmp(uv,ctx->uv,sizeof(uv)),"current attributes preserved");ctx->drawing=false;ctx->vertex_count=0;
 new_list(0x80000021u,GL_COMPILE);begin(GL_POINTS);dv(dp);end();end_list();auto *list=*find_list(0x80000021u);check(list&&list->count==3&&list->commands[1].op==ListOp::eval2,"semantic evaluator command captured");
 Drawable unavailable(nullptr,nullptr);ctx->drawable=&unavailable;
 for(int u=0;u<3;++u)for(int v=0;v<2;++v)ctx->maps2[8].coefficients[u][v][0]*=2;
 call_list(0x80000021u);check(!ctx->drawing&&ctx->vertex_count==1&&close_enough(ctx->vertices[0].position[0],2*h[0]),"list replay resolves live map and ends own primitive");ctx->error=GL_NO_ERROR;
 set_capability<false>(GL_AUTO_NORMAL);new_list(43,GL_COMPILE);set_capability<true>(GL_AUTO_NORMAL);end_list();check(!ctx->auto_normal,"compiled enable deferred");call_list(43);check(ctx->auto_normal,"AUTO_NORMAL list enable replay");
 ctx->maps2[0].enabled=true;ctx->maps2[0].coefficients[0][0][0]=.125;ctx->maps2[0].coefficients[0][0][1]=.25;ctx->maps2[0].coefficients[0][0][2]=.5;ctx->maps2[0].coefficients[0][0][3]=.75;
 ctx->maps2[3].enabled=true;ctx->maps2[3].coefficients[0][0][0]=99;
 ctx->maps2[6].enabled=true;ctx->maps2[6].coefficients[0][0][0]=.2;ctx->maps2[6].coefficients[0][0][1]=.4;ctx->maps2[6].coefficients[0][0][2]=.6;ctx->maps2[6].coefficients[0][0][3]=.8;
 ctx->maps2[7].enabled=true;ctx->maps2[7].coefficients[0][0][0]=999;
 ctx->color_material=true;const auto front=ctx->front_material,back=ctx->back_material;
 begin(GL_POINTS);d(.5,.25);check(ctx->vertex_count==1&&close_enough(ctx->vertices[0].position[0],2*h[0]),"vertex4 takes precedence over vertex3");
 check(ctx->vertices[0].color[0]==.125f&&ctx->vertices[0].color[3]==.75f&&ctx->vertices[0].uv[0]==.2f&&ctx->vertices[0].uv[3]==.8f,"evaluated color and highest arity texture attributes");
 check(!std::memcmp(&front,&ctx->front_material,sizeof(front))&&!std::memcmp(&back,&ctx->back_material,sizeof(back)),"color material state restored");ctx->drawing=false;
 ctx->drawing=true;fv(nullptr);check(ctx->error==GL_INVALID_VALUE,"null coordinate vector");ctx->drawing=false;ctx->error=GL_NO_ERROR;
 current=nullptr;delete ctx;std::puts("PASS EvalCoord2 tensor orders, extrapolation, rational analytic normals, state, dispatch and list capture; backend pixels remain open");
}
