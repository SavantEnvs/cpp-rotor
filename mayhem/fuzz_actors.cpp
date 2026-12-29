// Fuzz harness: drives a rotor supervisor tree with an operation sequence taken from the input.
// Each input byte-group selects an operation (spawn / ping / request / link / subscribe /
// registry / timer / shutdown / process); the supervisor is a single-threaded, loop-less one
// (the same shape as examples/dummy_supervisor.h), so every input is deterministic.
#include "rotor.hpp"
#include "dummy_supervisor.h"
#include <cstdint>
#include <cstddef>
#include <vector>
#include <string>

namespace r = rotor;

namespace payload {
struct ping_t {
    int value;
};
struct sample_req_t {
    struct response_t {
        int value;
    };
    int value;
};
} // namespace payload
namespace message {
using ping_t = r::message_t<payload::ping_t>;
}
using req_traits_t = r::request_traits_t<payload::sample_req_t>;

struct fuzz_sup_t : dummy_supervisor_t {
    using dummy_supervisor_t::dummy_supervisor_t;
    void enqueue(r::message_ptr_t message) noexcept override { put(std::move(message)); }
};

// ids of the application-level request timeouts; only these timers are fired by the harness
// (rotor's own init/shutdown timeouts are fatal by design: "supervisor request timeout" terminates).
static std::vector<r::request_id_t> g_app_timers;

struct fz_actor_t : r::actor_base_t {
    using r::actor_base_t::actor_base_t;
    r::address_ptr_t link_target;
    int reg_mode = 0; // registry plugin usage: none/register/discover/discover+link/delayed discover
    std::string svc_name;
    r::address_ptr_t svc_addr;
    int reply_mode = 0; // 0 reply, 1 ignore (timeout)
    int received = 0;
    std::vector<r::address_ptr_t> extra;

    void configure(r::plugin::plugin_base_t &plugin) noexcept override {
        r::actor_base_t::configure(plugin);
        plugin.with_casted<r::plugin::starter_plugin_t>([&](auto &p) {
            p.subscribe_actor(&fz_actor_t::on_ping);
            p.subscribe_actor(&fz_actor_t::on_req);
            p.subscribe_actor(&fz_actor_t::on_res);
        });
        plugin.with_casted<r::plugin::registry_plugin_t>([&](auto &p) {
            switch (reg_mode) {
            case 1: p.register_name(svc_name, address); break;
            case 2: p.discover_name(svc_name, svc_addr); break;
            case 3: p.discover_name(svc_name, svc_addr).link(true).callback([](auto, auto &) {}); break;
            case 4: p.discover_name(svc_name, svc_addr, true); break;
            default: break;
            }
        });
        plugin.with_casted<r::plugin::link_client_plugin_t>([&](auto &p) {
            if (link_target) {
                p.link(link_target, false, [](auto &) {});
            }
        });
    }
    bool on_unlink(const r::address_ptr_t &) noexcept override { return true; }
    void on_ping(message::ping_t &m) noexcept { received += m.payload.value; }
    void on_req(req_traits_t::request::message_t &m) noexcept {
        if (reply_mode == 0) {
            reply_to(m, m.payload.request_payload.value + 1);
        }
    }
    void on_res(req_traits_t::response::message_t &m) noexcept { received += m.payload.ee ? 1 : 2; }
    // Actors only send/subscribe while OPERATIONAL (the contract for a running actor); a failed or
    // shut-down actor is no longer a legitimate sender.
    bool usable() const noexcept { return state == r::state_t::OPERATIONAL; }
    void ping(const r::address_ptr_t &to, int v) { send<payload::ping_t>(to, v); }
    void req(const r::address_ptr_t &to, int v, int ms) {
        g_app_timers.push_back(request<payload::sample_req_t>(to, v).send(r::pt::milliseconds{ms}));
    }
    void sub_ping(const r::address_ptr_t &a) {
        // one subscription per (handler, address): that is a set in rotor (lifetime_plugin_t::points),
        // and unsubscribe() requires an existing one (lifetime.cpp: assert(it != points.end())).
        for (auto &e : extra) {
            if (e == a || a == address) return;
        }
        subscribe(&fz_actor_t::on_ping, a);
        extra.push_back(a);
    }
    void unsub_ping() {
        if (!extra.empty()) {
            auto a = extra.back();
            extra.pop_back();
            // NB: actor_base_t::unsubscribe(h, addr) routes through the *supervisor's* lifetime plugin
            // (supervisor_t::unsubscribe_actor), which only holds the supervisor's own points, so for a
            // plain actor we go through the actor's own lifetime plugin, which owns its subscription points.
            lifetime->unsubscribe(r::wrap_handler(*this, &fz_actor_t::on_ping), a);
        }
    }
};

// An actor without the registry plugin, which talks to registry_t by raw messages (as tests/030 does).
struct manual_actor_t : r::actor_base_t {
    using r::actor_base_t::actor_base_t;
    // clang-format off
    using plugins_list_t = std::tuple<
        r::plugin::address_maker_plugin_t,
        r::plugin::lifetime_plugin_t,
        r::plugin::init_shutdown_plugin_t,
        r::plugin::starter_plugin_t>;
    // clang-format on
    r::address_ptr_t registry;
    int received = 0;
    r::request_id_t last_promise = 0;

    void configure(r::plugin::plugin_base_t &plugin) noexcept override {
        r::actor_base_t::configure(plugin);
        plugin.with_casted<r::plugin::starter_plugin_t>([](auto &p) {
            p.subscribe_actor(&manual_actor_t::on_disc);
            p.subscribe_actor(&manual_actor_t::on_reg);
            p.subscribe_actor(&manual_actor_t::on_future);
        });
    }
    void on_disc(r::message::discovery_response_t &) noexcept { ++received; }
    void on_reg(r::message::registration_response_t &) noexcept { ++received; }
    void on_future(r::message::discovery_future_t &) noexcept { ++received; }
    void reg_op(int op, const std::string &name) {
        auto t = r::pt::milliseconds{5};
        switch (op) {
        case 0: request<r::payload::registration_request_t>(registry, name, address).send(t); break;
        case 1: request<r::payload::discovery_request_t>(registry, name).send(t); break;
        case 2: last_promise = request<r::payload::discovery_promise_t>(registry, name).send(t); break;
        case 3: send<r::payload::deregistration_service_t>(registry, name); break;
        case 4: send<r::payload::deregistration_notify_t>(registry, address); break;
        default: send<r::message::discovery_cancel_t::payload_t>(registry, last_promise, address); break;
        }
    }
};
using actor_ptr_t = r::intrusive_ptr_t<fz_actor_t>;

namespace {
struct cursor_t {
    const uint8_t *p;
    size_t n;
    uint8_t next() {
        if (!n) return 0;
        --n;
        return *p++;
    }
    bool done() const { return n == 0; }
};
} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size < 2) return -1;
    cursor_t c{data, size};
    g_app_timers.clear();
    r::system_context_t ctx;
    {
        auto sup = ctx.create_supervisor<fuzz_sup_t>().timeout(r::pt::milliseconds{50}).create_registry(true).finish();
        std::vector<actor_ptr_t> actors;
        static const char *names[] = {"a", "b", "svc", "x/y", ""};
        auto manual = sup->create_actor<manual_actor_t>().timeout(r::pt::milliseconds{50}).finish();
        manual->registry = sup->get_registry_address();
        auto spawn = [&](r::address_ptr_t link) {
            if (actors.size() >= 8) return;
            auto a = sup->create_actor<fz_actor_t>().timeout(r::pt::milliseconds{50}).finish();
            a->link_target = std::move(link);
            uint8_t m = c.next();
            a->reply_mode = m & 1;
            a->reg_mode = (m >> 1) % 5;
            a->svc_name = names[(m >> 4) % 5];
            actors.push_back(a);
        };
        sup->do_process();
        spawn({});
        spawn({});
        sup->do_process();
        int budget = 256;
        while (!c.done() && budget-- > 0) {
            uint8_t op = c.next() % 14;
            auto pick = [&]() -> actor_ptr_t { return actors[c.next() % actors.size()]; };
            switch (op) {
            case 0: spawn({}); break;
            case 1: { auto t = pick(); spawn(t->get_address()); break; }
            case 2: { auto a = pick(); auto b = pick(); if (a->usable()) a->ping(b->get_address(), c.next()); break; }
            case 3: { auto a = pick(); auto b = pick(); if (a->usable()) a->req(b->get_address(), c.next(), 1 + c.next() % 20); break; }
            case 4: { // subscribe to a live actor's address; the subscription is confirmed by processing
                auto a = pick(); auto b = pick();
                if (a->usable() && b->usable()) { a->sub_ping(b->get_address()); sup->do_process(); }
                break;
            }
            case 5: { auto a = pick(); sup->do_process(); // a subscription becomes a "point" once confirmed
                if (a->usable()) a->unsub_ping(); break; }
            case 6: pick()->do_shutdown(); break;
            case 7: sup->do_process(); break;
            case 8: { uint8_t o = c.next(); manual->reg_op(o % 6, names[c.next() % 5]); break; }
            case 9: { // fire a pending timer
                if (!g_app_timers.empty()) {
                    auto id = g_app_timers[c.next() % g_app_timers.size()];
                    auto it = sup->timers_map.find(id);
                    bool cancelled = c.next() & 1;
                    if (it != sup->timers_map.end()) {
                        auto *owner = it->second->owner;
                        sup->timers_map.erase(it);
                        owner->access<to::on_timer_trigger, r::request_id_t, bool>(id, cancelled);
                    }
                }
                break;
            }
            case 10: { // stringify
                auto &s = ctx.get_stringifier();
                auto m1 = r::make_message<payload::ping_t>(pick()->get_address(), c.next());
                auto m2 = r::make_message<r::payload::start_actor_t>(pick()->get_address());
                (void)s.stringify(*m1);
                (void)s.stringify(*m2);
                break;
            }
            case 11: sup->do_process(); break;
            case 12: sup->do_process(); break;
            default: { auto a = pick(); if (a->usable()) a->ping(a->get_address(), c.next()); break; }
            }
            if (actors.empty()) spawn({});
        }
        sup->do_process();
        sup->do_shutdown();
        sup->do_process();
        sup->timers_map.clear();
        actors.clear();
        manual.reset();
    }
    return 0;
}
