/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * 12_cpp - an app in C++ on the kit's C components.
 *
 * The board serves a small page that counts its visitors, and fetches that
 * page from itself every 5 seconds. What C++ adds here: objects that close
 * what they opened, std::string for text, and lambdas as request handlers.
 *
 * Needs Wi-Fi credentials on the board (see 04_wifi).
 */
#include <cstdio>
#include <memory>
#include <string>

#include "diag.h"
#include "net_http.h"
#include "net_http_server.h"
#include "net_provision.h"
#include "net_socket.h"
#include "net_wifi.h"
#include "osal.h"
#include "storage.h"

/* A mutex that deletes itself, and a lock that is given back at the end of
 * the block, whichever way the block is left. */
class Mutex {
public:
    Mutex() : handle_(osal_mutex_create()) {}
    ~Mutex() { if (handle_) osal_mutex_delete(handle_); }
    Mutex(const Mutex &) = delete;
    Mutex &operator=(const Mutex &) = delete;

    class Lock {
    public:
        explicit Lock(Mutex &m) : m_(m) { osal_mutex_lock(m_.handle_, OSAL_WAIT_FOREVER); }
        ~Lock() { osal_mutex_unlock(m_.handle_); }
        Lock(const Lock &) = delete;
        Lock &operator=(const Lock &) = delete;
    private:
        Mutex &m_;
    };

private:
    osal_mutex_t handle_;
};

/* Counts visitors. Each connection is a task of its own, hence the mutex. */
class Visitors {
public:
    int add()
    {
        Mutex::Lock lock(mutex_);
        return ++count_;
    }
private:
    Mutex mutex_;
    int count_ = 0;
};

/* A handler is a plain function pointer, so a lambda must not capture
 * anything. What it needs comes through the route's last field. */
static bool start_server(Visitors &visitors)
{
    static const http_route_t routes[] = {
        { "GET", "/", [](http_req_t *req, void *arg) {
            int n = static_cast<Visitors *>(arg)->add();
            std::string text = "Hello from C++, visitor " + std::to_string(n) + "\n";
            http_reply_text(req, 200, text.c_str());
        }, &visitors },
    };
    http_server_config_t config = {};
    config.routes = routes;
    config.route_count = 1;
    return http_server_start(&config) != nullptr;
}

/* app_main is called from C, so its name must not be changed by C++. */
extern "C" void app_main(void)
{
    static Visitors visitors;       /* static: the server uses it for ever */

    if (!storage_mount()) {
        printf("storage: mount failed\n");
        return;
    }
    net_provision_serial(3000);
    if (!net_wifi_connect(30000)) {
        printf("Wi-Fi: %s\n", net_wifi_last_error());
        return;
    }
    if (!start_server(visitors)) {
        printf("server: %s\n", net_last_error());
        return;
    }
    net_wifi_info_t info = {};
    net_wifi_get_info(&info);
    const std::string url = std::string("http://") + info.ip + "/";
    printf("Open %s in a browser\n", url.c_str());

    while (true) {
        auto body = std::make_unique<char[]>(256);      /* freed at the end of each turn */
        http_response_t resp = {};
        int n = http_get("http://127.0.0.1/", body.get(), 256, &resp);
        if (n < 0) {
            printf("GET failed: %s\n", net_last_error());
        } else {
            printf("status %d: %s", resp.status, body.get());
        }
        diag_print();
        osal_sleep_ms(5000);
    }
}
