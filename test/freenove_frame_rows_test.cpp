#include "freenove_frame_rows.h"
#include <cassert>
#include <vector>
int main(){
    std::vector<uint16_t> src(320*480);
    for(unsigned i=0;i<src.size();++i)src[i]=(uint16_t)((i*31337u)^(i>>8));
    uint16_t out[320];
    for(unsigned r=0;r<4;++r)for(int py=0;py<480;++py){
        auto row=FreenoveRows::row(r,py);
        FreenoveRows::copy(src.data(),row,out);
        uint32_t h=2166136261u;
        for(int px=0;px<320;++px){
            int sx=px,sy=py,w=320;
            switch(r){case 1:sx=py;sy=319-px;w=480;break;
                case 2:sx=319-px;sy=479-py;break;
                case 3:sx=479-py;sy=px;w=480;break;}
            int at=sy*w+sx;
            assert(row.offset+px*row.step==at);
            assert(out[px]==src[at]);
            h=(h^src[at])*16777619u;
        }
        assert(FreenoveRows::hash(src.data(),row)==h);
    }
}
