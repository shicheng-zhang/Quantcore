// Microbenchmark for Nexus core primitives (SPSCQueue, LimitOrderBook).
// Not a unit test. Build from the project root:
//   g++ -std=c++20 -O2 -o /tmp/bench_core nexus/tests/bench_core.cpp -I nexus/include
#include "spsc_queue.h"
#include "limit_order_book.h"

#include <chrono>
#include <cstdio>

using namespace nexus;

int main() {
    constexpr size_t N = 1000000;
    SPSCQueue<Event, 65536> q;
    Event ev{};
    ev.type = EventType::ORDER_BOOK_UPDATE;
    ev.price = 100.0;
    ev.quantity = 1.0;

    auto t0 = std::chrono::steady_clock::now();
    size_t pushed = 0, popped = 0;
    Event out{};
    while (pushed < N) {
        while (pushed < N && q.push(ev)) ++pushed;
        while (q.pop(out)) ++popped;
    }
    auto t1 = std::chrono::steady_clock::now();
    double ns = std::chrono::duration<double, std::nano>(t1 - t0).count();
    std::printf("SPSCQueue push+pop: %zu pairs, %.1f ns/pair, %.1f M ops/s\n",
                popped, ns / static_cast<double>(popped), (2.0 * popped) / (ns / 1e9) / 1e6);

    LimitOrderBook lob;
    constexpr size_t M = 200000;
    auto t2 = std::chrono::steady_clock::now();
    for (size_t i = 0; i < M; ++i) {
        Event e{};
        e.type = EventType::ORDER_BOOK_UPDATE;
        e.side = (i % 2) ? Side::BUY : Side::SELL;
        e.price = 100.0 + static_cast<double>(i % 100) * 0.05;
        e.quantity = 10.0 + static_cast<double>(i % 50);
        lob.update(e);
    }
    auto t3 = std::chrono::steady_clock::now();
    double ns2 = std::chrono::duration<double, std::nano>(t3 - t2).count();
    std::printf("LimitOrderBook update: %zu updates, %.1f ns/update, %.2f M updates/s\n",
                M, ns2 / static_cast<double>(M), M / (ns2 / 1e9) / 1e6);
    return 0;
}
