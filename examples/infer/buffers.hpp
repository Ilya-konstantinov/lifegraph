#pragma once

struct Plain {
    int field;
    int tag;
};

void stamp(Plain* p);
void prepare(Plain* p);
void consume(Plain* p);
void publish(Plain* p);  // External implementation; effects unknown.
