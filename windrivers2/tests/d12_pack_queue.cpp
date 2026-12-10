#include "d12_pack.hpp"
static void test(Gpu &g) {
    g.commands();
    REQUIRE(g.fence->GetCompletedValue()==0);
    g.submit(); g.reset();
    g.copy_pixels(4,0xff00ff00); g.reset();
    g.copy_pixels(4,0xffff0000);
    REQUIRE(g.fence->GetCompletedValue()==3);
}
int main(){return run("d12-pack-queue",test);}
