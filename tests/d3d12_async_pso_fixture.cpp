// The workers of APPLE_AGX_D3D12_ASYNC_PSO against a host thread pool.
#include "win32_threadpool_shim.h"
#include "agx_d3d12_async_pso.h"

struct Pso { std::atomic<int> mapped{0}, compiled{0}, level{9}; };
struct Gate { std::mutex lock; std::condition_variable changed; bool open = true; std::atomic<int> inside{0}; };
static Gate gate;
static std::atomic<int> hurried{0}; // map steps at the normal priority
static std::atomic<int> running{0};
static std::mutex order_lock;
static std::vector<const Pso *> maps, compiles; // in the order they ran
static void step(void *context, Pso *pso, AgxPsoStep what, UINT64 queued_at) {
    if (context != &gate || !queued_at || (priority != THREAD_PRIORITY_BELOW_NORMAL && priority != THREAD_PRIORITY_NORMAL)) std::abort();
    const int now = ++running;
    if (now > most_concurrent) most_concurrent = now;
    ++gate.inside;
    { std::unique_lock<std::mutex> guard(gate.lock); gate.changed.wait(guard, [] { return gate.open; }); }
    pso->level = priority.load();
    if (what == kAgxPsoMap && pso->level == 0) ++hurried;
    { std::lock_guard<std::mutex> guard(order_lock); (what == kAgxPsoMap ? maps : compiles).push_back(pso); }
    ++(what == kAgxPsoMap ? pso->mapped : pso->compiled);
    --running;
}
static void set_gate(bool open) { std::lock_guard<std::mutex> guard(gate.lock); gate.open = open; gate.changed.notify_all(); }
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); return 1; } } while (0)
using Queue = AgxD3d12AsyncPso<Pso>;
static int submit(Queue &q, Pso &p) { return q.Submit(step, &gate, &p, 1); }
static void until(std::atomic<int> &value, int want) { while (value.load() < want) std::this_thread::yield(); }
static void close_gate() { set_gate(false); gate.inside = 0; maps.clear(); compiles.clear(); }
int main() {
    { // unused: nothing is created, nothing waits
        auto q = std::make_unique<Queue>();
        Pso p;
        q->Forget(&p);
        CHECK(!q->Take(&p));
        q->Front(&p);
        q->Shutdown();
        CHECK(!pools && !works);
    }
    { // maps before compiles; what an execution needs is compiled first; destroy
        auto q = std::make_unique<Queue>();
        Pso p[8];
        close_gate();
        CHECK(submit(*q, p[0]) == 1 && submit(*q, p[1]) == 1);
        until(gate.inside, 2); // both workers stand in the map steps of 0 and 1
        for (int i = 2; i < 8; ++i) CHECK(submit(*q, p[i]) == 1);
        q->Front(&p[6]);
        q->Front(&p[4]);
        q->Front(&p[6]); // again: its place stays
        CHECK(q->Take(&p[5]) && !q->Take(&p[5])); // the caller compiles it
        q->Forget(&p[7]);
        std::atomic<int> forgotten{0};
        std::thread destroyer([&] { q->Forget(&p[0]); forgotten = 1; });
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        CHECK(!forgotten); // a worker is in it
        set_gate(true);
        destroyer.join();
        const int compiled = p[0].compiled; // done before Forget returned, or never
        for (int i : {1, 2, 3, 4, 6}) until(p[i].compiled, 1);
        q->Shutdown();
        CHECK(p[0].compiled == compiled && !p[5].compiled && !p[7].compiled && !p[5].mapped && !p[7].mapped);
        for (int i : {1, 2, 3, 4, 6}) CHECK(p[i].compiled == 1 && p[i].mapped <= 1);
        // what an execution or a destruction waits for runs at the normal priority, the rest below it
        CHECK(p[4].level == 0 && p[6].level == 0 && p[2].level == -1 && p[3].level == -1);
        // the needed ones start before every other compile (two workers: either may end first)
        CHECK(compiles[0] == &p[6] || compiles[0] == &p[4]);
        CHECK(!pools && !works);
        CHECK(submit(*q, p[5]) == -1); // no worker after the device is gone
    }
    { // a compile that already runs is raised for the thread that waits, and only for that job
        auto q = std::make_unique<Queue>();
        Pso p[4];
        CHECK(submit(*q, p[0]) == 1);
        until(p[0].compiled, 1);
        q->Forget(&p[0]);
        CHECK(p[0].level == -1);
        close_gate();
        hurried = 0;
        CHECK(submit(*q, p[1]) == 1 && submit(*q, p[2]) == 1);
        until(gate.inside, 2);
        q->Hurry(&p[1]);
        q->Hurry(&p[3]); // nobody has it
        set_gate(true);
        until(p[1].mapped, 1);
        CHECK(submit(*q, p[3]) == 1);
        for (int i : {1, 2, 3}) until(p[i].compiled, 1);
        q->Shutdown();
        CHECK(p[2].level == -1 && p[3].level == -1 && !handles);
        CHECK(hurried == 1);
    }
    { // every waiting map step comes before the first compile, unless one is needed
        auto q = std::make_unique<Queue>();
        Pso p[40];
        close_gate();
        for (auto &x : p) CHECK(submit(*q, x) == 1);
        set_gate(true);
        for (auto &x : p) until(x.compiled, 1);
        q->Shutdown();
        CHECK(maps.size() == 40 && compiles.size() == 40);
        for (auto &x : p) CHECK(x.mapped == 1 && x.compiled == 1);
        // oldest first; the other worker may overtake the one that has p[0]
        CHECK(compiles[0] == &p[0] || compiles[0] == &p[1]);
    }
    { // bounded
        auto q = std::make_unique<Queue>();
        std::vector<std::unique_ptr<Pso>> p;
        close_gate();
        for (UINT i = 0; i < Queue::kDepth; ++i) {
            p.push_back(std::make_unique<Pso>());
            CHECK(submit(*q, *p.back()) == 1);
        }
        Pso more;
        CHECK(submit(*q, more) == 0);
        q->Forget(p[200].get());
        CHECK(submit(*q, more) == 1); // its place is free again
        std::thread opener([] { std::this_thread::sleep_for(std::chrono::milliseconds(30)); set_gate(true); });
        q->Shutdown(); // the steps inside end, no other starts
        CHECK(!running && !more.mapped && !more.compiled && compiles.empty());
        opener.join();
        CHECK(!pools && !works);
    }
    { // no worker: refused for good, no pool left behind
        auto q = std::make_unique<Queue>();
        Pso p;
        no_work = 1;
        CHECK(submit(*q, p) == -1);
        no_work = 0;
        CHECK(submit(*q, p) == -1);
        CHECK(!pools && !works);
        q->Shutdown();
    }
    { // creations, executions and destructions from several threads
        auto q = std::make_unique<Queue>();
        std::atomic<int> ran{0}, own{0}, refused{0};
        std::vector<std::thread> threads;
        for (UINT t = 0; t < 4; ++t) threads.emplace_back([&] {
            for (UINT i = 0; i < 2000; ++i) {
                auto p = std::make_unique<Pso>();
                const int result = submit(*q, *p);
                if (result < 0) std::abort();
                if (!result) ++refused;
                if (i % 3 == 0) q->Front(p.get());
                if (i % 3 == 1 && result) { // an execution: here or by a worker, never neither
                    if (q->Take(p.get())) ++own;
                    else until(p->compiled, 1);
                }
                q->Forget(p.get());
                if (p->compiled > 1 || p->mapped > 1) std::abort();
                ran += p->compiled;
                std::memset(static_cast<void *>(p.get()), 0xcc, sizeof(Pso)); // a late worker would trip on it
            }
        });
        for (auto &t : threads) t.join();
        q->Shutdown();
        CHECK(ran + own > 0 && ran + own + refused <= 8000);
        CHECK(!pools && !works);
    }
    CHECK(most_concurrent == 2);
    std::puts("ASYNC_PSO_PASS");
}
