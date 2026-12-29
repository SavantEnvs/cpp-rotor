// Reproducer for registry_plugin_t::on_registration (src/rotor/plugin/registry.cpp:87), public API only:
// ONE supervisor with create_registry(true), three plain actors, no raw messages, no second registry.
//   A registers "a"; B discovers "a"; both reach OPERATIONAL. A is asked to shut down and (observed) B shuts
//   down in the same pass. C, created meanwhile, registers "b" and links to B, so it is shut down while its
//   registration request is still in flight: registry_plugin_t::handle_shutdown() clears register_map, then
//   the registry's registration_response reaches on_registration(), which asserts (and derefs end() when
//   asserts are off). Build against librotor (asserts on) and run; it aborts at registry.cpp:87.
#include "rotor.hpp"
#include "dummy_supervisor.h"
namespace r = rotor;
struct sup_t : dummy_supervisor_t {
    using dummy_supervisor_t::dummy_supervisor_t;
    void enqueue(r::message_ptr_t m) noexcept override { put(std::move(m)); }
};
struct actor_t : r::actor_base_t {
    using r::actor_base_t::actor_base_t;
    int mode = 0; // 1: register "b" and link to `target`; 2: discover "svc"
    r::address_ptr_t target, found;
    void configure(r::plugin::plugin_base_t &plugin) noexcept override {
        r::actor_base_t::configure(plugin);
        plugin.with_casted<r::plugin::registry_plugin_t>([&](auto &p) {
            if (mode == 1) p.register_name("b", address);
            if (mode == 3) p.register_name("a", address);
            if (mode == 2) p.discover_name("a", found);
        });
        plugin.with_casted<r::plugin::link_client_plugin_t>([&](auto &p) {
            if (target) p.link(target, false, [](auto &) {});
        });
    }
    bool on_unlink(const r::address_ptr_t &) noexcept override { return true; }
};
int main() {
    r::system_context_t ctx;
    auto sup = ctx.create_supervisor<sup_t>().timeout(r::pt::milliseconds{50}).create_registry(true).finish();
    auto a = sup->create_actor<actor_t>().timeout(r::pt::milliseconds{50}).finish();
    a->mode = 3;
    auto b = sup->create_actor<actor_t>().timeout(r::pt::milliseconds{50}).finish();
    b->mode = 2;
    sup->do_process();
    a->do_shutdown();
    auto c = sup->create_actor<actor_t>().timeout(r::pt::milliseconds{50}).finish();
    c->mode = 1;
    c->target = b->get_address();
    sup->do_process();
    sup->do_shutdown();
    sup->do_process();
}
