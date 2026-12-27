// Is the link to the correct member known immediately after construction?
#if defined(__clang__)
extern "C" void clang_analyzer_eval(bool);
#define CHECK(e) clang_analyzer_eval(e)
#else
extern "C" void __analyzer_eval(int);
#define CHECK(e) __analyzer_eval(e)
#endif

struct Options { int value = 0; };
struct Block {
    const Options *target;
    explicit Block(const Options *o) : target(o) {}
};
struct Rep {
    Options options, index_options;
    Block data, index;
    Rep() : data(&options), index(&index_options) {}
};

void probe() {
    Rep r;
    CHECK(r.data.target == &r.options);        // TRUE
    CHECK(r.data.target == &r.index_options);  // FALSE
    CHECK(r.index.target == &r.options);       // FALSE
    CHECK(r.index.target == &r.index_options); // TRUE
    CHECK(r.data.target == r.index.target);   // FALSE
    r.index.target = r.data.target;
    CHECK(r.data.target == r.index.target);   // TRUE
    CHECK(r.index.target == &r.index_options); // FALSE
}
