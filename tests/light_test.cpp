#include "../picolume_receiver/LightTest.h"
#include <cassert>
int main() {
    LightTest test{};
    const char *id = "0123456789ABCDEF";
    assert(!test.parse("PL5 0123456789ABCDEF 7 2 164 0 0 100 72 100 123456",id,7));
    assert(!test.parse("PL5 0123456789ABCDEF 7 2 164 0 0 100 72 20 123456",id,8));
    assert(!test.parse("PL5 0123456789ABCDEF 7 2 164 0 0 100 72 20 123456","different",7));
    assert(test.parse("PL5 0123456789ABCDEF 7 2 164 0 0 100 72 20 123456",id,7));
    assert(test.rgb==0x123456 && test.offset==72 && test.count==20);
    assert(test.lit(0,0) && test.lit(10,1250) && !test.lit(0,5000));
    test.pattern=1;
    assert(test.lit(0,0)&&test.lit(19,0)&&!test.lit(20,0));
    test.count=4096;
    for (unsigned pattern=1;pattern<=3;++pattern){
        test.pattern=pattern;
        int lit=0;
        for (unsigned i=0;i<4096;++i) lit+=test.lit(i,2000);
        assert(lit>0 && lit<=16);
    }
}
