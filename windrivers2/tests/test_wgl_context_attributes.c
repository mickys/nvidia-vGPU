#include "../src/um/osvgpu_wgl_context.h"
#include <stdio.h>

int main(void)
{
    static const struct {
        const char *name;
        int attrs[11];
        enum osvgpu_wgl_context_choice want;
    } cases[] = {
        {"empty",{0},OSWGL_LEGACY},
        {"1.0",{OSWGL_MAJOR,1,OSWGL_MINOR,0},OSWGL_LEGACY},
        {"2.1",{OSWGL_MAJOR,2,OSWGL_MINOR,1},OSWGL_BAD_VERSION},
        {"pre-profile mask ignored",{OSWGL_MAJOR,1,OSWGL_MINOR,1,OSWGL_PROFILE,3},OSWGL_LEGACY},
        {"3.0 compatibility",{OSWGL_MAJOR,3,OSWGL_MINOR,0,OSWGL_PROFILE,2},OSWGL_BAD_VERSION},
        {"3.1 promoted",{OSWGL_MAJOR,3,OSWGL_MINOR,1},OSWGL_BAD_VERSION},
        {"3.2 default core",{OSWGL_MAJOR,3,OSWGL_MINOR,2},OSWGL_BAD_VERSION},
        {"3.3 core",{OSWGL_MAJOR,3,OSWGL_MINOR,3,OSWGL_PROFILE,1},OSWGL_BAD_VERSION},
        {"3.3 forward core",{OSWGL_MAJOR,3,OSWGL_MINOR,3,OSWGL_PROFILE,1,OSWGL_FLAGS,2},OSWGL_BAD_VERSION},
        {"3.3 debug core",{OSWGL_MAJOR,3,OSWGL_MINOR,3,OSWGL_PROFILE,1,OSWGL_FLAGS,1},OSWGL_BAD_VERSION},
        {"3.3 forward and debug core",{OSWGL_MAJOR,3,OSWGL_MINOR,3,OSWGL_FLAGS,3},OSWGL_BAD_VERSION},
        {"4.0 core",{OSWGL_MAJOR,4,OSWGL_MINOR,0,OSWGL_PROFILE,1},OSWGL_BAD_VERSION},
        {"4.6 compatibility",{OSWGL_MAJOR,4,OSWGL_MINOR,6,OSWGL_PROFILE,2},OSWGL_BAD_VERSION},
        {"3.3 compatibility",{OSWGL_MAJOR,3,OSWGL_MINOR,3,OSWGL_PROFILE,2},OSWGL_BAD_VERSION},
        {"4.6 core",{OSWGL_MAJOR,4,OSWGL_MINOR,6,OSWGL_PROFILE,1},OSWGL_BAD_VERSION},
        {"last value wins",{OSWGL_MAJOR,4,OSWGL_MAJOR,1,OSWGL_FLAGS,7,OSWGL_FLAGS,0},OSWGL_LEGACY},
        {"invalid profile",{OSWGL_MAJOR,3,OSWGL_MINOR,3,OSWGL_PROFILE,3},OSWGL_BAD_PROFILE},
        {"forward flag below 3",{OSWGL_FLAGS,2},OSWGL_BAD_VERSION},
        {"unknown attribute",{0x7fff,1},OSWGL_BAD_PARAMETER},
        {"unsupported plane",{OSWGL_LAYER,1},OSWGL_BAD_PIXEL_FORMAT}
    };
    if (osvgpu_choose_context(NULL)!=OSWGL_LEGACY) return 1;
    for (unsigned i=0;i<sizeof(cases)/sizeof(cases[0]);i++) {
        if (osvgpu_choose_context(cases[i].attrs)!=cases[i].want) {
            fprintf(stderr,"FAIL WGL attributes %s\n",cases[i].name);
            return 1;
        }
    }
    if (osvgpu_choose_experimental_context(0) != OSWGL_CORE ||
        osvgpu_choose_experimental_context(OSWGL_DEBUG) != OSWGL_CORE_DEBUG ||
        osvgpu_choose_experimental_context(OSWGL_FORWARD) != OSWGL_CORE_FORWARD ||
        osvgpu_choose_experimental_context(OSWGL_FORWARD | OSWGL_DEBUG) != OSWGL_CORE_FORWARD_DEBUG ||
        osvgpu_choose_experimental_context(4) != OSWGL_BAD_PARAMETER) return 1;
    puts("PASS WGL context attributes");
    return 0;
}
