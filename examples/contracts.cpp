// Opaque ownership contract. Implementations are deliberately unavailable.
namespace app {
template<class T> struct Handle {
    Handle();
    Handle(const Handle&);
    Handle& operator=(const Handle&);
    ~Handle();
    T* operator->() const;
};
struct Device {};
using DeviceRef = Handle<Device>;
struct Client { DeviceRef target; };
struct Engine {
    Handle<Client> client;
    DeviceRef device;
    Engine() { client->target = device; }
};
struct Worker { Device* target; ~Worker(); };
struct Manual {
    Worker worker;
    Device* device;
    Device* observer;
    Manual(Device* d) : device(d), observer(d) {
        worker.target = device;
    }
    ~Manual();
};
}
