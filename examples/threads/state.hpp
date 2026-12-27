#pragma once
#include <mutex>

struct Item {
    int refs = 1;
    int data = 7;
    void pin() { ++refs; }
    void drop() { if (--refs == 0) delete this; }
    int read() const { return data; }
};

struct State {
    std::mutex gate;
    Item* current = new Item;
    void replace() {
        auto fresh = new Item;
        current->drop();
        current = fresh;
    }
    ~State() { current->drop(); }
};
void locked(State*);
void split(State*);
void writer(State*);
void together(State*);
void interrupted(State*);
