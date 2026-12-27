#include <memory>
struct B;
struct A { std::shared_ptr<B> b; void close(); ~A(); };
struct B { std::shared_ptr<A> a; void close(); ~B(){ a->close(); } };
A::~A(){ b->close(); }
struct Engine { A a; B b; };
