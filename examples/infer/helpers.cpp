#include "buffers.hpp"

void prepare(Plain* p) {
    stamp(p);
    p->tag = 2;
}

void consume(Plain* p) {
    stamp(p);
    delete p;
}
