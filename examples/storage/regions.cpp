struct Buffer { int x; int y; };
struct Metadata { int value; };
void publish(Buffer*);
void build_frame() {
    Buffer* decode = new Buffer;
    decode->x = 17;
    Metadata* frame = new Metadata;
    frame->value = 3;
    delete decode;
    Buffer* upload = new Buffer;
    upload->y = 23;
    delete upload;
    delete frame;
}

void notify() {
    Buffer* output = new Buffer;
    publish(output);
    delete output;
}
