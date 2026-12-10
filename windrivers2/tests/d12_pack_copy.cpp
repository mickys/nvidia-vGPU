#include "d12_pack.hpp"
static void test(Gpu &g) {
    g.commands();
    // Cross the UMD's 65,280-byte packet boundary. Verify both guard bands.
    g.copy_pixels(16385,0xff804020);
}
int main(){return run("d12-pack-copy",test);}
