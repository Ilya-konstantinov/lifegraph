#include "state.hpp"

void locked(State* s) {
    s->gate.lock();
    Item* p = s->current;
    p->pin();
    p->read();
    p->drop();
    s->gate.unlock();
}

void split(State* s) {
    s->gate.lock();
    Item* p = s->current;
    p->pin();
    s->gate.unlock();
    p->read();
    s->gate.lock();
    p->drop();
    s->gate.unlock();
}

void writer(State* s) {
    s->gate.lock();
    s->replace();
    s->gate.unlock();
}
