// SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors
// SPDX-License-Identifier: Apache-2.0
//
// liberps in a C++ process. The headers are C and C++. This class owns a runtime with its thread.
// Exceptions must not leave the functions of the platform table, since the library is C.
//
// Run: build/<cc>/nos_cpp [off | software | hardware | auto]
#include "demo.h"

#include <atomic>
#include <chrono>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

// ---- integration ------------------------------------------------------------------------------------------

class Erps
{
  public:
    explicit Erps(nos &platform_context)
    {
        erps_platform_t p = nos_platform; // or fill in the table here, with static member functions
        p.notify = &Erps::on_event;
        erps_rt_t *rt = nullptr;
        check(erps_rt_create(&p, &platform_context, nullptr, &rt), "erps_rt_create");
        runtime.reset(rt);
        check(erps_rt_start(rt), "erps_rt_start");
    }

    void apply(const erps_ring_config_t &ring)
    {
        char why[160] = "";
        if (erps_rt_ring_apply(runtime.get(), &ring, 0, why, sizeof why) != ERPS_OK)
            throw std::runtime_error(std::string(ring.cfg.name) + ": " + why);
    }

    std::string command(const std::string &line)
    {
        std::string text;
        (void)erps_rt_exec(runtime.get(), line.c_str(), &Erps::append, &text); // errors are in the text
        return text;
    }

  private:
    struct Destroy {
        void operator()(erps_rt_t *rt) const
        {
            (void)erps_rt_destroy(rt);
        }
    };
    std::unique_ptr<erps_rt_t, Destroy> runtime;

    static void check(erps_err_t rc, const char *what)
    {
        if (rc != ERPS_OK)
            throw std::runtime_error(std::string(what) + ": " + erps_strerror(rc));
    }

    static void append(void *text, const char *part)
    {
        static_cast<std::string *>(text)->append(part);
    }

    // In the ERPS thread: pass it on to your event bus or state database.
    static void on_event(void *, const erps_ring_t *ring, const erps_event_t *event) noexcept
    {
        if (event->type == ERPS_EV_STATE_CHANGE && ring->config->cfg.role == ERPS_ROLE_RPL_OWNER)
            changes++;
    }

  public:
    static inline std::atomic<unsigned> changes{ 0 };
};

// ---- demonstration ----------------------------------------------------------------------------------------

int main(int argc, char **argv)
{
    demo d;
    if (!demo_begin(&d, argc, argv))
        return 2;
    int rc = 1;
    try {
        std::vector<std::unique_ptr<Erps>> switches;
        for (int i = 0; i < DEMO_SWITCHES; i++) {
            switches.push_back(std::make_unique<Erps>(d.nos[i]));
            switches.back()->apply(demo_ring(&d, i));
        }
        rc = demo_story(
            &d, [](void *, unsigned ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); },
            nullptr);
        std::cout << switches[0]->command("show erps") << "state changes of the owner: " << Erps::changes
                  << "\n";
    } catch (const std::exception &e) {
        std::cerr << e.what() << "\n";
    }
    demo_end(&d);
    return rc;
}
