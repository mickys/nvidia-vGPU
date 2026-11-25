#include <cstdio>
#include "../src/um/osvgpu_gl_icd.cpp"
int main() {
 auto *ctx = new Context(nullptr,1);ctx->list_space=new ListSpace;current=ctx;
 tex_parameter_i(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
 if(ctx->error) return 2;
 new_list(91,GL_COMPILE);
 tex_parameter_i(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
 GLenum error=ctx->error;ctx->error=GL_NO_ERROR;end_list();
 if(error) {std::printf("FAIL scalar TexParameteri rejected during GL_COMPILE: 0x%x\n",unsigned(error));return 91;}
 GLfloat value=0;get_tex_parameter_fv(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,&value);
 if(value!=GL_NEAREST)return 92;
 call_list(91);get_tex_parameter_fv(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,&value);
 if(value!=GL_LINEAR)return 93;
 new_list(92,GL_COMPILE_AND_EXECUTE);
 tex_parameter_f(GL_TEXTURE_2D,GL_TEXTURE_PRIORITY,0.375f);end_list();
 get_tex_parameter_fv(GL_TEXTURE_2D,GL_TEXTURE_PRIORITY,&value);if(value!=0.375f)return 94;
 tex_parameter_f(GL_TEXTURE_2D,GL_TEXTURE_PRIORITY,1);call_list(92);
 get_tex_parameter_fv(GL_TEXTURE_2D,GL_TEXTURE_PRIORITY,&value);if(value!=0.375f)return 95;
 new_list(93,GL_COMPILE);tex_parameter_i(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR_MIPMAP_LINEAR);
 if(ctx->error!=GL_INVALID_ENUM)return 96;
 ctx->error=GL_NO_ERROR;end_list();call_list(93);
 get_tex_parameter_fv(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,&value);if(value!=GL_LINEAR)return 97;
 std::puts("PASS deferred texture parameter lists, compile-and-execute, priority precision and invalid controls");return 0;
}
