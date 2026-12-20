#include "searches/idle_lease_cache.h"

#include <atomic>
#include <iostream>
#include <set>
#include <thread>
#include <vector>

struct World {
    static inline std::atomic_int living{0};
    World() { ++living; }
    ~World() { --living; }
    int value{};
};
using Pool = forevertas::IdleLeaseCache<int, World>;

int main() {
    Pool pool(2);
    std::vector<Pool::Lease> active;
    std::set<const World*> distinct;
    for (int i=0; i<6; ++i) {
        active.push_back(pool.acquire(0));
        distinct.insert(&*active.back());
        active.back()->value = i;
    }
    if (distinct.size()!=6 || World::living!=6) return 1;
    while (active.size()>2) active.pop_back();
    if (World::living!=4 || active[0]->value!=0 || active[1]->value!=1) return 2;
    active.clear();
    if (World::living!=2) {std::cerr<<"more than two idle worlds after last release\n"; return 3;}
    {
        auto pin = pool.acquire(1);
        pin->value = 82;
        pool.dropIf([](int key) {return key==1;});
        if (pin->value!=82) return 4;
    }
    std::vector<std::thread> threads;
    for (int j=0; j<8; ++j) threads.emplace_back([&]{
        for(int i=0;i<100;++i) {auto pin=pool.acquire(i%3); ++pin->value;}
    });
    for(auto &t:threads) t.join();
    if (World::living>2) return 5;
    pool.dropIf([](int){return true;});
    if (World::living!=0) return 6;
    std::cout<<"bounded lease release, active isolation, backend drop, and 800 acquisitions passed\n";
}
