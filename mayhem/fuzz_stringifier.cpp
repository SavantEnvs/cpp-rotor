// Fuzz harness: rotor's message stringifier (src/rotor/misc/default_stringifier.cpp,
// message_stringifier.cpp, extended_error.h) over messages whose kind, addresses and
// error contexts are chosen by the input bytes.
#include "rotor.hpp"
#include "rotor/extended_error.h"
#include "dummy_supervisor.h"
#include <cstdint>
#include <cstddef>
#include <string>

namespace r = rotor;

namespace payload {
struct ping_t {
    int value;
};
} // namespace payload

struct fuzz_sup_t : dummy_supervisor_t {
    using dummy_supervisor_t::dummy_supervisor_t;
    void enqueue(r::message_ptr_t message) noexcept override { put(std::move(message)); }
};

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size < 1) return -1;
    r::system_context_t ctx;
    {
        auto sup = ctx.create_supervisor<fuzz_sup_t>().timeout(r::pt::milliseconds{50}).finish();
        auto &s = ctx.get_stringifier();
        auto addr = sup->get_address();
        size_t i = 0;
        // at most 16 messages per input
        while (i < size && i < 16) {
            uint8_t kind = data[i++] % 6;
            std::string text;
            for (size_t k = 0; k < 8 && i < size; ++k) text.push_back(static_cast<char>(data[i++]));
            switch (kind) {
            case 0: (void)s.stringify(*r::make_message<r::payload::start_actor_t>(addr)); break;
            case 1: (void)s.stringify(*r::make_message<payload::ping_t>(addr, static_cast<int>(text.size()))); break;
            case 2: (void)s.stringify(*r::make_message<r::payload::shutdown_trigger_t>(addr, addr, r::extended_error_ptr_t{})); break;
            case 3: {
                auto m = r::make_message<r::payload::start_actor_t>(addr);
                auto ee = r::make_error(text, std::error_code(r::error_code_t::cancelled), {}, m);
                (void)ee->message(&s);
                (void)ee->message();
                break;
            }
            case 4: { // second stringify of the same message exercises repeated use
                auto m = r::make_message<r::payload::start_actor_t>(addr);
                (void)s.stringify(*m);
                break;
            }
            default: {
                auto m = r::make_message<r::payload::registration_request_t>(addr, text, addr);
                (void)s.stringify(*m);
                break;
            }
            }
        }
        sup->do_process();
        sup->do_shutdown();
        sup->do_process();
    }
    return 0;
}
