#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <climits>
#include "../src/um/osvgpu_gl_icd.cpp"
static void check(bool ok,const char *why){if(!ok){std::fprintf(stderr,"FAIL %s\n",why);std::exit(1);}}
int main(){
 auto *ctx=new Context(nullptr,1);ctx->list_space=new ListSpace;current=ctx;
 auto get=reinterpret_cast<void(APIENTRY*)(GLenum,GLint,GLenum,GLenum,GLvoid*)>(dispatch().slots[281]);
 const GLubyte source[16]={0,17,85,255,255,0,0,0,1,2,3,4,255,255,255,128};
 tex_image2d(GL_TEXTURE_2D,0,GL_RGBA,2,2,0,GL_RGBA,GL_UNSIGNED_BYTE,source);check(ctx->error==GL_NO_ERROR,"real CPU texture upload");
 pixel_store_i(GL_PACK_ALIGNMENT,1);
 const GLenum formats[]={GL_RED,GL_GREEN,GL_BLUE,GL_ALPHA,GL_RGB,GL_RGBA,GL_LUMINANCE,GL_LUMINANCE_ALPHA};
 const unsigned components[]={1,1,1,1,3,4,1,2};
 const GLubyte expected[8][16]={{0,255,1,255},{17,0,2,255},{85,0,3,255},{255,0,4,128},{0,17,85,255,0,0,1,2,3,255,255,255},{0,17,85,255,255,0,0,0,1,2,3,4,255,255,255,128},{102,255,6,255},{102,255,255,0,6,4,255,128}};
 for(unsigned f=0;f<8;++f){GLubyte output[80];memset(output,0xa5,sizeof(output));get(GL_TEXTURE_2D,0,formats[f],GL_UNSIGNED_BYTE,output+1);check(ctx->error==GL_NO_ERROR&&!memcmp(output+1,expected[f],4*components[f]),"all eight component selections and luminance sums");for(unsigned i=0;i<sizeof(output);++i)if(i==0||i>4*components[f])check(output[i]==0xa5,"component output byte guards");}
 const GLenum types[]={GL_UNSIGNED_BYTE,GL_BYTE,GL_UNSIGNED_SHORT,GL_SHORT,GL_UNSIGNED_INT,GL_INT,GL_FLOAT};const unsigned sizes[]={1,1,2,2,4,4,4};
 const GLuint values[6][4]={{0,17,85,255},{255,8,42,127},{0,4369,21845,65535},{65535,0x0888,0x2aaa,32767},{0,0x11111111u,0x55555555u,0xffffffffu},{0xffffffffu,0x08888888u,0x2aaaaaaau,0x7fffffffu}};
 const GLfloat floats[]={0,GLfloat(17.0/255),GLfloat(85.0/255),1};
 for(unsigned t=0;t<7;++t)for(GLint swap:{GL_FALSE,GL_TRUE}){GLubyte out[96];memset(out,0xa5,sizeof(out));pixel_store_i(GL_PACK_SWAP_BYTES,swap);get(GL_TEXTURE_2D,0,GL_RGBA,types[t],out+1);check(ctx->error==GL_NO_ERROR,"all seven scalar output types");for(unsigned c=0;c<4;++c){GLubyte bytes[4];if(t==6)memcpy(bytes,&floats[c],4);else memcpy(bytes,&values[t][c],sizes[t]);if(swap&&sizes[t]>1)std::reverse(bytes,bytes+sizes[t]);check(!memcmp(out+1+c*sizes[t],bytes,sizes[t]),"fixed scalar conversion values and per-component byte swapping");}check(out[0]==0xa5&&out[1+16*sizes[t]]==0xa5,"unaligned output guards");}
 ctx->pack=PixelStoreState{};pixel_store_i(GL_PACK_ALIGNMENT,8);pixel_store_i(GL_PACK_ROW_LENGTH,4);pixel_store_i(GL_PACK_SKIP_ROWS,1);pixel_store_i(GL_PACK_SKIP_PIXELS,1);
 GLubyte packed[96];memset(packed,0xa5,sizeof(packed));get(GL_TEXTURE_2D,0,GL_RGB,GL_UNSIGNED_BYTE,packed);for(unsigned i=0;i<sizeof(packed);++i){GLubyte want=0xa5;if(i>=19&&i<25)want=expected[4][i-19];if(i>=35&&i<41)want=expected[4][6+i-35];check(packed[i]==want,"aligned row length skips and untouched row padding");}
 ctx->pack=PixelStoreState{1};pixel_store_i(GL_PACK_ROW_LENGTH,1);GLubyte overlap[32];memset(overlap,0xa5,sizeof(overlap));get(GL_TEXTURE_2D,0,GL_RGBA,GL_UNSIGNED_BYTE,overlap);check(!memcmp(overlap,source,4)&&!memcmp(overlap+4,source+8,8)&&overlap[12]==0xa5,"row_length below width uses defined overlapping destinations");
 ctx->pack=PixelStoreState{1};pixel_transfer_f(GL_RED_SCALE,0);pixel_transfer_f(GL_GREEN_BIAS,1);pixel_transfer_i(GL_MAP_COLOR,GL_TRUE);GLubyte unchanged[16];get(GL_TEXTURE_2D,0,GL_RGBA,GL_UNSIGNED_BYTE,unchanged);check(!memcmp(unchanged,source,16),"query bypasses scale bias and pixel maps");ctx->pixel_transfer=PixelTransferState{};
 const GLubyte mip[]={128,64,32,16};tex_image2d(GL_TEXTURE_2D,1,GL_RGBA,1,1,0,GL_RGBA,GL_UNSIGNED_BYTE,mip);GLubyte got[20];memset(got,0xa5,sizeof(got));get(GL_TEXTURE_2D,1,GL_RGBA,GL_UNSIGNED_BYTE,got);check(!memcmp(got,mip,4)&&got[4]==0xa5,"mip level dimensions");
 new_list(97,GL_COMPILE);get(GL_TEXTURE_2D,0,GL_RGBA,GL_UNSIGNED_BYTE,got);end_list();check(!memcmp(got,source,16)&&(*find_list(97))->count==0,"query executes immediately and is not recorded");
 bind_texture(GL_TEXTURE_2D,11);memset(got,0xa5,sizeof(got));get(GL_TEXTURE_2D,0,GL_RGBA,GL_UNSIGNED_BYTE,got);check(got[0]==0xa5&&ctx->error==GL_NO_ERROR,"undefined object image no write");bind_texture(GL_TEXTURE_2D,0);
 tex_image2d(GL_TEXTURE_2D,0,GL_RGB,2,2,0,GL_RGBA,GL_UNSIGNED_BYTE,source);get(GL_TEXTURE_2D,0,GL_ALPHA,GL_UNSIGNED_BYTE,got);for(unsigned i=0;i<4;++i)check(got[i]==255,"RGB storage implicit alpha one");
 const GLubyte one_d_source[]={9,18,27,255, 36,45,54,255, 63,72,81,255, 90,99,108,255};
 GLubyte one_d_output[16]={};
 tex_image1d(GL_TEXTURE_1D,0,GL_RGBA,4,0,GL_RGBA,GL_UNSIGNED_BYTE,one_d_source);
 get(GL_TEXTURE_1D,0,GL_RGBA,GL_UNSIGNED_BYTE,one_d_output);
 check(ctx->error==GL_NO_ERROR&&!std::memcmp(one_d_output,one_d_source,sizeof(one_d_source)),"1D GetTexImage selects one-dimensional storage");
 pixel_store_i(GL_PACK_ROW_LENGTH,INT_MAX);pixel_store_i(GL_PACK_SKIP_ROWS,INT_MAX);
 memset(one_d_output,0xa5,sizeof(one_d_output));
 get(GL_TEXTURE_1D,0,GL_RGBA,GL_UNSIGNED_BYTE,one_d_output);
 check(ctx->error==GL_NO_ERROR&&!std::memcmp(one_d_output,one_d_source,sizeof(one_d_source)),
       "1D GetTexImage ignores row length and row skips");
 ctx->pack=PixelStoreState{};
 auto error_case=[&](GLenum target,GLint level,GLenum format,GLenum type,GLenum error){memset(got,0xa5,sizeof(got));ctx->error=GL_NO_ERROR;get(target,level,format,type,got);check(ctx->error==error,"query validation error");for(auto v:got)check(v==0xa5,"errors preserve output");};
 error_case(GL_PROXY_TEXTURE_1D,0,GL_RGBA,GL_UNSIGNED_BYTE,GL_INVALID_ENUM);error_case(GL_PROXY_TEXTURE_2D,0,GL_RGBA,GL_UNSIGNED_BYTE,GL_INVALID_ENUM);error_case(GL_TEXTURE_2D,-1,GL_RGBA,GL_UNSIGNED_BYTE,GL_INVALID_VALUE);error_case(GL_TEXTURE_2D,max_texture_levels,GL_RGBA,GL_UNSIGNED_BYTE,GL_INVALID_VALUE);error_case(GL_TEXTURE_2D,0,GL_COLOR_INDEX,GL_UNSIGNED_BYTE,GL_INVALID_ENUM);error_case(GL_TEXTURE_2D,0,GL_RGBA,GL_DOUBLE,GL_INVALID_ENUM);
 ctx->error=GL_NO_ERROR;get(GL_TEXTURE_2D,0,GL_RGBA,GL_UNSIGNED_BYTE,reinterpret_cast<GLvoid*>(UINTPTR_MAX-1));check(ctx->error==GL_INVALID_OPERATION,"pointer wrap rejected before write");ctx->error=GL_NO_ERROR;pixel_store_i(GL_PACK_ROW_LENGTH,INT_MAX);pixel_store_i(GL_PACK_SKIP_ROWS,INT_MAX);get(GL_TEXTURE_2D,0,GL_RGBA,GL_FLOAT,got);check(ctx->error==GL_INVALID_OPERATION,"huge pack span rejected");ctx->pack=PixelStoreState{};ctx->error=GL_NO_ERROR;
 get(GL_TEXTURE_2D,0,GL_RGBA,GL_UNSIGNED_BYTE,nullptr);check(ctx->error==GL_INVALID_OPERATION,"null output rejected");ctx->error=GL_NO_ERROR;ctx->drawing=true;get(GL_TEXTURE_2D,0,GL_RGBA,GL_UNSIGNED_BYTE,got);check(ctx->error==GL_INVALID_OPERATION,"Begin End rejection");ctx->drawing=false;
 current=nullptr;delete ctx;std::puts("PASS GetTexImage ordinal281 formats, seven scalar types, pack rows/skips/swaps, transfer bypass, 1D/2D objects, mips and errors; native qualification remains open");
}
