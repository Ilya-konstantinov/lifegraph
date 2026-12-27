#include "buffers.hpp"

// The first buffer dies before the second allocation.
void sequential() {
    Plain* decode = new Plain;
    Plain* view = decode;
    prepare(view);
    delete decode;
    Plain* upload = new Plain;
    upload->field = 42;
    delete upload;
}

// Both buffers are live during the call to prepare.
void nested() {
    Plain* frame = new Plain;
    frame->field = 10;
    Plain* tile = new Plain;
    prepare(tile);
    delete tile;
    frame->tag = 11;
    delete frame;
}

// consume is responsible for destruction, including through an alias.
void transferred() {
    Plain* packet = new Plain;
    Plain* alias = packet;
    consume(alias);
}

// Only the declaration of publish is available. Keep this out of main.
void external() {
    Plain* output = new Plain;
    publish(output);
    delete output;
}

int main() {
    sequential();
    nested();
    transferred();
}
