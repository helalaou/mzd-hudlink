// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 The HUDLink authors (see AUTHORS).
//
// Tests for the bridge's decoder (nav.cpp) and HUD sender (hud/hud_send.cpp).
// They run on the build machine, not on the head unit: tests/bridge/run.sh
// builds them with the machine's own C++ compiler.
//
// Both files are compiled unchanged. The OEM functions they call (see oem/)
// are replaced by the fakes below, which record every message sent to the
// HUD, and the tests feed nav_on_devmgr_msg() device manager messages laid
// out as on the head unit (see nav.cpp). Each test runs in a process of its
// own, so it starts with a fresh bridge, as jciCARPLAY does. run.sh builds
// with much shorter times than the head unit uses (see kTick below), so the
// timed behaviour takes a fraction of a second to test.
//
//   bridge_test              run every test
//   bridge_test NAME...      run the named tests

#include "patch.h"
#include "hud/hud_send.h"
#include "oem/libjcivbsnaviclient.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <mutex>
#include <string>
#include <vector>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

bool       g_enabled = true;
std::FILE *g_logf    = nullptr;

// ---- The fake OEM libraries ----------------------------------------------------

namespace {

// One HUD update: the icon message (SetHUDDisplayMsgReq) and the road name
// message (SetHUD_Display_Msg2) that the sender always sends together.
struct Frame {
    unsigned    icon;
    unsigned    dist;   // distanceValue, the distance times 10
    unsigned    unit;   // HUD distance unit: 1 m, 2 mi, 3 km, 5 ft
    unsigned    sync;   // text_ID3, the sync bit of the icon message
    std::string road;
};

std::mutex         g_mu;
std::vector<Frame> g_frames;           // every complete update, oldest first
Frame              g_pending;          // an icon message waiting for its road name
bool               g_have_pending = false;
std::vector<unsigned> g_refused;       // icons of the icon messages refused while
                                       // g_refuse is set
std::atomic<bool>  g_refuse{false};    // refuse every message, like a bus that is down
std::atomic<int>   g_connect_fails{0}; // refuse this many bus connections
std::atomic<int>   g_connects{0};      // connection attempts

} // namespace

void *JCIDBUS_conn_create(void *, int)
{
    static int conn;
    return &conn;
}

int JCIDBUS_conn_connect(void *, const char *, int, void *)
{
    g_connects++;
    if (g_connect_fails.load() > 0) { g_connect_fails--; return 0; }
    return 1;
}

int  JCIDBUS_worker_start(void *)    { return 0; }
void JCIDBUS_worker_stop(void *)     {}
void JCIDBUS_conn_disconnect(void *) {}
void JCIDBUS_conn_free(void *)       {}

int VBS_NAVI_SetHUDDisplayMsgReq(void *, VbsNaviHudDisplay *d, void *, void *, void *)
{
    std::lock_guard<std::mutex> lk(g_mu);
    if (g_refuse) { g_refused.push_back(d->nextManeuverInfo); return -1; }
    g_pending = Frame{d->nextManeuverInfo, d->distanceValue, d->distanceUnit,
                      d->text_ID3, std::string()};
    g_have_pending = true;
    return 0;
}

int VBS_NAVI_TMC_SetHUD_Display_Msg2(void *, VbsNaviHudMsg2 *m, void *, void *, void *)
{
    std::lock_guard<std::mutex> lk(g_mu);
    if (g_refuse) return -1;
    if (!g_have_pending) {
        std::fprintf(stderr, "road name sent without an icon message\n");
        std::abort();
    }
    g_pending.road = m->guidancePointName ? m->guidancePointName : "(null)";
    g_frames.push_back(g_pending);
    g_have_pending = false;
    return 0;
}

int VBS_NAVI_GetHUDStatus(void *conn, void *cb, void *user)
{
    // The car has a HUD.
    reinterpret_cast<void (*)(void *, unsigned char, void *)>(cb)(conn, 1, user);
    return 0;
}

// ---- Helpers -------------------------------------------------------------------

namespace {

int g_failures = 0;

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            std::fprintf(stderr, "    %s:%d: CHECK(%s) failed\n", __FILE__,    \
                         __LINE__, #cond);                                     \
            g_failures++;                                                      \
        }                                                                      \
    } while (0)

// The keep-alive interval the tests are built with (HUDLINK_TICK_MS in
// run.sh). Waits below are given in ticks.
constexpr int kTick = HUDLINK_TICK_MS;

void sleep_ticks(int ticks) { usleep(static_cast<useconds_t>(ticks * kTick) * 1000); }

std::vector<Frame> frames()
{
    std::lock_guard<std::mutex> lk(g_mu);
    return g_frames;
}

size_t frame_count() { return frames().size(); }

// Waits up to `ticks` keep-alive ticks for `pred` to hold.
bool wait_for(const std::function<bool()> &pred, int ticks = 50)
{
    for (int waited = 0; waited <= ticks * kTick; waited += 1) {
        if (pred()) return true;
        usleep(1000);
    }
    return pred();
}

// The latest update, or an empty Frame if there is none.
Frame last()
{
    std::vector<Frame> f = frames();
    return f.empty() ? Frame{0, 0, 0, 0, std::string()} : f.back();
}

bool is_clear(const Frame &f) { return f.icon == 0 && f.dist == 0 && f.road == " "; }

// Waits for the HUD to show a frame with this icon and road name.
bool wait_shown(unsigned icon, const char *road, int ticks = 50)
{
    return wait_for([&]() { Frame f = last(); return f.icon == icon && f.road == road; },
                    ticks);
}

// Waits for the HUD to be cleared, and then for the sender to finish the
// clear: it resets the decoder after the clear frame has gone out, and a
// message sent before that is dropped (in a car, the next guidance message
// comes a second later).
bool wait_clear(int ticks = 50)
{
    bool cleared = wait_for([&]() { return is_clear(last()); }, ticks);
    sleep_ticks(2);
    return cleared;
}

// True if any update from `from` on shows this icon.
bool shown_since(size_t from, unsigned icon)
{
    std::vector<Frame> f = frames();
    for (size_t i = from; i < f.size(); ++i) if (f[i].icon == icon) return true;
    return false;
}

void put32(std::vector<uint8_t> &b, int off, uint32_t v) { std::memcpy(&b[off], &v, 4); }
void put16(std::vector<uint8_t> &b, int off, uint16_t v) { std::memcpy(&b[off], &v, 2); }
void putstr(std::vector<uint8_t> &b, int off, const char *s)
{
    if (s) std::strncpy(reinterpret_cast<char *>(&b[off]), s, 256);
}

// A maneuver of the route, as the iPhone describes it (see nav.cpp).
struct Man {
    uint32_t    idx;
    uint32_t    type;         // maneuverType (CPManeuverType)
    const char *road;         // afterManeuverRoadName
    const char *desc;         // maneuverDesc, the instruction text
    uint32_t    drive_side;   // 0 right-hand traffic, 1 left-hand traffic
    uint32_t    junction;     // junctionType: 1 roundabout
    int16_t     exit_angle;   // junctionElementExitAngle, degrees
};

// Delivers a maneuver message (0x8059, 840 bytes).
void maneuver(const Man &m)
{
    std::vector<uint8_t> b(840, 0);
    put32(b, 0x00, 0x8059);
    put32(b, 0x1c, 0x3ff);                     // validInfo
    put32(b, 0x20, m.idx << 16);
    putstr(b, 0x24, m.desc);
    put32(b, 0x124, m.desc ? static_cast<uint32_t>(std::strlen(m.desc)) : 0);
    put32(b, 0x128, m.type);
    putstr(b, 0x12c, m.road);
    put32(b, 0x33c, m.drive_side);
    put32(b, 0x340, m.junction);
    put16(b, 0x346, static_cast<uint16_t>(m.exit_angle));
    nav_on_devmgr_msg(b.data(), static_cast<long>(b.size()));
}

// Delivers a guidance message (0x8058, 1628 bytes): the next maneuver is
// `head`, `metres` away; `listed` is the number of entries in maneuverList.
void guidance(uint32_t head, uint32_t metres, uint32_t listed = 1)
{
    std::vector<uint8_t> b(1628, 0);
    put32(b, 0x000, 0x8058);
    put32(b, 0x34c, metres);
    put16(b, 0x458, static_cast<uint16_t>(head));
    put16(b, 0x656, static_cast<uint16_t>(listed));
    nav_on_devmgr_msg(b.data(), static_cast<long>(b.size()));
}

// Maneuver types (CPManeuverType) and HUD icons used below.
constexpr uint32_t kStartRoute = 11, kFollowRoad = 5, kLeft = 1, kRight = 2,
                   kStraight = 3, kArriveRight = 25, kRoundaboutExit2 = 29;
constexpr unsigned HUD_STRAIGHT = 1, HUD_LEFT = 2, HUD_RIGHT = 3,
                   HUD_DESTINATION_RIGHT = 34;

// The start of a route: "start route" (index 0) and the maneuvers after it.
void route(const std::vector<Man> &rest)
{
    maneuver(Man{0, kStartRoute, "", "Head north"});
    for (const Man &m : rest) maneuver(m);
}

// The distance a HUD frame shows for a number of metres, in the units this
// test build uses.
struct Shown { unsigned dist, unit; };
#if HUDLINK_IMPERIAL
// Feet to the nearest 10 below 0.1 mile, then miles to one decimal place.
const Shown k300m = {2, 2};       // 0.19 mi -> 0.2 mi
const Shown k1234m = {8, 2};      // 0.77 mi -> 0.8 mi
const Shown k100m = {3300, 5};    // 328 ft -> 330 ft
const Shown k150km = {932, 2};    // 93.2 mi
const Shown kNone = {0, 5};       // no distance: 0 ft
#else
// Metres below 1 km, then kilometres to one decimal place.
const Shown k300m = {3000, 1};
const Shown k1234m = {12, 3};
const Shown k100m = {1000, 1};
const Shown k150km = {1500, 3};
const Shown kNone = {0, 1};       // no distance: 0 m
#endif

bool shows(const Frame &f, const Shown &s) { return f.dist == s.dist && f.unit == s.unit; }

// ---- Tests ---------------------------------------------------------------------

// The sender has cleared the HUD at start-up (see start_sender).

void test_first_turn_waits_for_its_distance()
{
    route({Man{1, kLeft, "Main St"}});
    // The guidance names the turn before it gives a distance to it, as at the
    // start of a route. Drawing now would show "0 m".
    guidance(1, 0);
    sleep_ticks(5);
    CHECK(frame_count() == 1);

    guidance(1, 300);
    CHECK(wait_shown(HUD_LEFT, "Main St"));
    CHECK(shows(last(), k300m));
}

void test_distance_units()
{
    route({Man{1, kRight, "Oak Ave"}});
    guidance(1, 1234);
    CHECK(wait_shown(HUD_RIGHT, "Oak Ave"));
    CHECK(shows(last(), k1234m));
    guidance(1, 100);
    CHECK(wait_for([]() { return shows(last(), k100m); }));
}

void test_new_maneuver_makes_the_hud_redraw()
{
    route({Man{1, kLeft, "Main St"}, Man{2, kRight, "Oak Ave"}});
    guidance(1, 300);
    CHECK(wait_shown(HUD_LEFT, "Main St"));
    unsigned first = last().sync;

    // A distance update keeps the sync bit.
    guidance(1, 100);
    CHECK(wait_for([]() { return shows(last(), k100m); }));
    CHECK(last().sync == first);

    // The next maneuver changes it.
    guidance(2, 300);
    CHECK(wait_shown(HUD_RIGHT, "Oak Ave"));
    CHECK(last().sync != first);
}

void test_keep_alive_repeats_the_frame()
{
    route({Man{1, kLeft, "Main St"}});
    guidance(1, 300);
    CHECK(wait_shown(HUD_LEFT, "Main St"));
    size_t n = frame_count();
    sleep_ticks(6);
    std::vector<Frame> f = frames();
    CHECK(f.size() >= n + 3);
    for (size_t i = n; i < f.size(); ++i)
        CHECK(f[i].icon == HUD_LEFT && f[i].road == "Main St" && shows(f[i], k300m));
}

void test_road_name_falls_back_to_the_instruction()
{
    route({Man{1, kLeft, "", "Turn left at the lights"}});
    guidance(1, 300);
    CHECK(wait_shown(HUD_LEFT, "Turn left at the lights"));
}

void test_icons()
{
    route({Man{1, kStraight, "A"},
           Man{2, kArriveRight, "B"},
           Man{3, kRoundaboutExit2, "C", "", 0, 1, 90},     // right-hand traffic
           Man{4, kRoundaboutExit2, "D", "", 0, 1, 0},
           Man{5, kRoundaboutExit2, "E", "", 0, 1, -90},
           Man{6, kRoundaboutExit2, "F", "", 1, 1, 90},      // left-hand traffic
           Man{7, kRoundaboutExit2, "G", "", 1, 1, 0},
           Man{8, kRoundaboutExit2, "H", "", 1, 1, -90}});
    guidance(1, 300);
    CHECK(wait_shown(HUD_STRAIGHT, "A"));
    guidance(2, 300);
    CHECK(wait_shown(HUD_DESTINATION_RIGHT, "B"));
    // Roundabout icons (37..48 for right-hand traffic) follow the exit
    // angle, as checked on the HUD: right 40, straight on 43, left 46.
    guidance(3, 300);
    CHECK(wait_shown(40, "C"));
    guidance(4, 300);
    CHECK(wait_shown(43, "D"));
    guidance(5, 300);
    CHECK(wait_shown(46, "E"));
    // Left-hand traffic (49..60) goes round the other way: right 58,
    // straight on 55, left 52.
    guidance(6, 300);
    CHECK(wait_shown(58, "F"));
    guidance(7, 300);
    CHECK(wait_shown(55, "G"));
    guidance(8, 300);
    CHECK(wait_shown(52, "H"));
}

void test_clear_on_request_stops_the_keep_alive()
{
    route({Man{1, kLeft, "Main St"}});
    guidance(1, 300);
    CHECK(wait_shown(HUD_LEFT, "Main St"));

    hud_request_clear();
    CHECK(wait_clear());
    size_t n = frame_count();
    sleep_ticks(6);
    CHECK(!shown_since(n, HUD_LEFT));
}

void test_same_route_again_after_a_clear()
{
    route({Man{1, kLeft, "Main St"}});
    guidance(1, 300);
    CHECK(wait_shown(HUD_LEFT, "Main St"));
    hud_request_clear();
    CHECK(wait_clear());

    // The same route started again begins with the same maneuver, which must
    // not be dropped as unchanged.
    route({Man{1, kLeft, "Main St"}});
    guidance(1, 300);
    CHECK(wait_shown(HUD_LEFT, "Main St"));
}

void test_far_maneuver_shows_its_own_distance()
{
    // After a turn, the next one can be a long highway drive away.
    route({Man{1, kLeft, "Main St"}, Man{2, kRight, "Exit 12"}});
    guidance(1, 300);
    CHECK(wait_shown(HUD_LEFT, "Main St"));
    guidance(2, 150000);
    CHECK(wait_shown(HUD_RIGHT, "Exit 12"));
    CHECK(shows(last(), k150km));
}

// ---- Picking the maneuver to show ------------------------------------------------

void test_context_entries_before_the_first_turn()
{
    // Google Maps can start a route with "follow the road" entries, which are
    // not shown; the guidance head then names the first of them.
    route({Man{1, kFollowRoad, "Main St"},
           Man{2, kFollowRoad, "Main St"},
           Man{3, kRight, "Oak Ave"}});
    guidance(1, 300);
    CHECK(wait_shown(HUD_RIGHT, "Oak Ave"));
}

// A long route, sent the way the iPhone sends it: a few maneuvers at a time,
// ahead of the car (see the car logs described in nav.cpp).
void test_long_route_sent_a_few_at_a_time()
{
    const int kLength = 300;
    std::vector<std::string> roads;
    for (int i = 0; i <= kLength; ++i) roads.push_back("Road " + std::to_string(i));
    auto send = [&](int i) {
        maneuver(Man{static_cast<uint32_t>(i), (i % 2) ? kLeft : kRight, roads[i].c_str()});
    };
    maneuver(Man{0, kStartRoute, "", "Head north"});
    for (int i = 1; i <= 4; ++i) send(i);
    for (int head = 1; head <= kLength; ++head) {
        guidance(head, 300);
        if (head + 4 <= kLength) send(head + 4);
        if (head % 50 == 0 || head == kLength) {
            CHECK(wait_shown((head % 2) ? HUD_LEFT : HUD_RIGHT, roads[head].c_str()));
        }
    }
}

void test_new_route_soon_after_arriving_does_not_show_the_old_one()
{
    route({Man{1, kLeft, "Old 1"}, Man{2, kArriveRight, "Home"}});
    guidance(2, 30);
    CHECK(wait_shown(HUD_DESTINATION_RIGHT, "Home"));

    // A new route within two minutes of arriving, whose guidance comes before
    // its list. Its head is lower than the old one: it is a new list.
    size_t n = frame_count();
    guidance(1, 300);
    sleep_ticks(4);
    CHECK(!shown_since(n, HUD_LEFT));
    route({Man{1, kRight, "New 1"}});
    CHECK(wait_shown(HUD_RIGHT, "New 1"));
    CHECK(shows(last(), k300m));
    CHECK(!shown_since(n, HUD_LEFT));
}

void test_missing_maneuvers_are_waited_for_not_skipped()
{
    route({Man{1, kLeft, "R1"}, Man{2, kLeft, "R2"}, Man{3, kRight, "R3"},
           Man{4, kStraight, "R4"}});
    guidance(3, 300);
    CHECK(wait_shown(HUD_RIGHT, "R3"));

    // The HUD is cleared, which forgets the list, but the iPhone carries on
    // with it: maneuvers 3 and 4 are not sent again.
    hud_request_clear();
    CHECK(wait_clear());
    size_t n = frame_count();
    guidance(3, 250);
    maneuver(Man{5, kLeft, "R5"});
    maneuver(Man{6, kArriveRight, "Home"});
    sleep_ticks(6);
    // R5 is not the next maneuver: showing it would point the wrong way.
    CHECK(!shown_since(n, HUD_LEFT));

    guidance(5, 300);
    CHECK(wait_shown(HUD_LEFT, "R5"));
}

void test_context_entry_completes_the_way_to_the_next_turn()
{
    maneuver(Man{0, kStartRoute, "", "Head north"});
    maneuver(Man{2, kRight, "Oak Ave"});
    guidance(1, 300);
    sleep_ticks(4);
    CHECK(frame_count() == 1);   // maneuver 1 is not known yet
    maneuver(Man{1, kFollowRoad, "Main St"});
    CHECK(wait_shown(HUD_RIGHT, "Oak Ave"));
}

void test_next_maneuver_without_a_distance_is_not_drawn_with_the_old_one()
{
    route({Man{1, kLeft, "Main St"}, Man{2, kRight, "Oak Ave"}});
    guidance(1, 300);
    CHECK(wait_shown(HUD_LEFT, "Main St"));
    size_t n = frame_count();
    guidance(2, 0);
    sleep_ticks(6);
    CHECK(!shown_since(n, HUD_RIGHT));

    guidance(2, 100);
    CHECK(wait_shown(HUD_RIGHT, "Oak Ave"));
    CHECK(shows(last(), k100m));
}

void test_route_without_distances_is_still_drawn()
{
    // Google Maps in the car's logs: the guidance keeps naming the start of
    // the route as the next maneuver and never gives a distance.
    route({Man{1, kRight, "Loretta St"}, Man{2, kLeft, "Murray Ave"}});
    guidance(0, 0, 2);
    sleep_ticks(5);
    CHECK(frame_count() == 1);   // first it waits for a distance
    for (int i = 0; i < 15; ++i) { guidance(0, 0, 2); sleep_ticks(1); }
    CHECK(wait_shown(HUD_RIGHT, "Loretta St"));
    CHECK(shows(last(), kNone));
    // A distance that comes later is shown.
    guidance(0, 300, 2);
    CHECK(wait_for([]() { return shows(last(), k300m); }));
}

void test_wait_for_a_distance_ends_without_more_messages()
{
    route({Man{1, kLeft, "Main St"}});
    guidance(1, 0);
    CHECK(wait_shown(HUD_LEFT, "Main St"));
    CHECK(shows(last(), kNone));
}

void test_maneuver_without_a_distance_is_repeated_and_cleared()
{
    route({Man{1, kLeft, "Main St"}});
    guidance(1, 0);
    CHECK(wait_shown(HUD_LEFT, "Main St"));
    size_t n = frame_count();
    sleep_ticks(6);
    std::vector<Frame> f = frames();
    CHECK(f.size() >= n + 3);
    for (size_t i = n; i < f.size(); ++i)
        CHECK(f[i].icon == HUD_LEFT && f[i].road == "Main St" && shows(f[i], kNone));
    guidance(1, 0, 0);   // the guidance lists no maneuver any more
    CHECK(wait_clear());
}

void test_maneuver_sent_again_replaces_its_copy()
{
    route({Man{1, kLeft, "Road 1"}, Man{2, kLeft, "Road 2"}, Man{3, kLeft, "Road 3"},
           Man{4, kRight, "Road 4"}, Man{5, kLeft, "Road 5"}});
    guidance(1, 300);
    CHECK(wait_shown(HUD_LEFT, "Road 1"));

    // The iPhone updates maneuver 3 on its own.
    maneuver(Man{3, kRight, "Road 3, updated"});
    guidance(3, 300);
    CHECK(wait_shown(HUD_RIGHT, "Road 3, updated"));
    // The rest of the list is still there.
    guidance(4, 300);
    CHECK(wait_shown(HUD_RIGHT, "Road 4"));
}

void test_maneuver_named_before_it_arrives_is_shown_with_its_distance()
{
    // Parked at the start of a route, the guidance message can come first,
    // and the next one may be a minute away.
    maneuver(Man{0, kStartRoute, "", "Head north"});
    guidance(1, 300);
    sleep_ticks(3);
    maneuver(Man{1, kLeft, "Main St"});
    CHECK(wait_shown(HUD_LEFT, "Main St"));
    CHECK(shows(last(), k300m));
}

void test_guidance_before_the_list_at_route_start()
{
    // The iPhone can name the next maneuver before it sends the list.
    guidance(1, 300);
    route({Man{1, kLeft, "Main St"}});
    CHECK(wait_shown(HUD_LEFT, "Main St"));
    CHECK(shows(last(), k300m));
}

void test_new_list_waits_for_its_own_guidance()
{
    route({Man{1, kLeft, "A1"}, Man{2, kLeft, "A2"}, Man{3, kLeft, "A3"}});
    guidance(3, 300);
    CHECK(wait_shown(HUD_LEFT, "A3"));
    size_t n = frame_count();

    // A recalculated route. Its indexes are positions in the new list, so
    // the old head says nothing about it.
    route({Man{1, kRight, "B1"}, Man{2, kRight, "B2"}, Man{3, kRight, "B3"}});
    sleep_ticks(5);
    CHECK(!shown_since(n, HUD_RIGHT));

    guidance(1, 300);
    CHECK(wait_shown(HUD_RIGHT, "B1"));
}

// ---- When the phone stops guiding -----------------------------------------------

// The times run.sh builds with (HUDLINK_UNLISTED_CLEAR_MS and
// HUDLINK_QUIET_CLEAR_MS), in ticks.
constexpr int kUnlisted = HUDLINK_UNLISTED_CLEAR_MS / HUDLINK_TICK_MS;
constexpr int kQuiet    = HUDLINK_QUIET_CLEAR_MS / HUDLINK_TICK_MS;

// Shows "Main St" and "Oak Ave" as maneuvers 1 and 2, with 1 on the HUD.
void show_a_route()
{
    route({Man{1, kLeft, "Main St"}, Man{2, kRight, "Oak Ave"}});
    guidance(1, 300);
    CHECK(wait_shown(HUD_LEFT, "Main St"));
}

void test_hud_clears_when_the_guidance_lists_no_maneuver()
{
    // What Waze sends when it takes over the turn-by-turn session: guidance
    // with no maneuver in it, and nothing after that.
    show_a_route();
    guidance(0, 0, 0);
    CHECK(wait_clear(kUnlisted + 20));
    size_t n = frame_count();
    sleep_ticks(6);
    CHECK(!shown_since(n, HUD_LEFT));
}

void test_brief_guidance_without_a_maneuver_is_ignored()
{
    show_a_route();
    size_t n = frame_count();
    guidance(0, 0, 0);
    sleep_ticks(kUnlisted / 3);
    guidance(1, 300);
    sleep_ticks(2 * kUnlisted);
    std::vector<Frame> f = frames();
    for (size_t i = n; i < f.size(); ++i) CHECK(!is_clear(f[i]));
    CHECK(last().icon == HUD_LEFT && last().road == "Main St");
}

void test_hud_keeps_the_route_while_the_guidance_pauses()
{
    // The iPhone can be quiet for a minute while the car waits at a light.
    show_a_route();
    sleep_ticks(kQuiet * 2 / 3);
    CHECK(last().icon == HUD_LEFT && last().road == "Main St");
}

void test_hud_clears_when_the_guidance_goes_quiet_and_comes_back()
{
    show_a_route();
    CHECK(wait_clear(kQuiet * 3));

    // The route carries on: the next guidance message shows it again.
    guidance(2, 300);
    CHECK(wait_shown(HUD_RIGHT, "Oak Ave"));
}

void test_quiet_after_arriving_forgets_the_route()
{
    // After arriving, the iPhone stops sending guidance.
    route({Man{1, kLeft, "Main St"}, Man{2, kArriveRight, "Home"}});
    guidance(2, 30);
    CHECK(wait_shown(HUD_DESTINATION_RIGHT, "Home"));
    CHECK(wait_clear(kQuiet * 3));

    // A late guidance message for the old route does not bring it back.
    size_t n = frame_count();
    guidance(2, 10);
    sleep_ticks(6);
    CHECK(!shown_since(n, HUD_DESTINATION_RIGHT));
}

void test_late_guidance_after_navigation_ended_is_ignored()
{
    show_a_route();
    hud_request_clear();   // CarPlay stopped giving directions
    CHECK(wait_clear());

    size_t n = frame_count();
    guidance(2, 100);
    sleep_ticks(6);
    CHECK(!shown_since(n, HUD_RIGHT));
}

void test_update_from_before_a_clear_is_not_drawn()
{
    show_a_route();
    hud_request_clear();
    CHECK(wait_clear());

    // What the decoder passes on while it is still handling a message that
    // came before the clear: the cleared maneuver, with its distance.
    size_t n = frame_count();
    hud_on_status(1);
    hud_on_next_turn("Main St", 1, 4, 0, 0);
    hud_on_distance(300000, 1);
    sleep_ticks(6);
    CHECK(!shown_since(n, HUD_LEFT));
}

void test_failed_clear_is_tried_again()
{
    show_a_route();

    // The service bus is down when navigation ends, as it can be while
    // switching between CarPlay and Android Auto.
    g_refuse = true;
    hud_request_clear();
    sleep_ticks(6);
    {
        std::lock_guard<std::mutex> lk(g_mu);
        // Tried on every tick, and only clears from the first one on: the
        // keep-alive must not send the maneuver again. (A keep-alive already
        // on its way when the bus went down may come first.)
        size_t first = 0;
        while (first < g_refused.size() && g_refused[first] != 0) ++first;
        CHECK(first <= 1);
        CHECK(g_refused.size() - first >= 3);
        for (size_t i = first; i < g_refused.size(); ++i) CHECK(g_refused[i] == 0);
    }

    g_refuse = false;
    CHECK(wait_clear());
    size_t n = frame_count();
    sleep_ticks(6);
    CHECK(!shown_since(n, HUD_LEFT));
}

void test_failed_clear_with_nothing_shown_is_not_repeated()
{
    // Navigation ends while the bus is down and nothing is on the HUD.
    g_refuse = true;
    hud_request_clear();
    sleep_ticks(6);
    std::lock_guard<std::mutex> lk(g_mu);
    CHECK(g_refused.size() == 1);
}

// ---- Reaching the HUD ------------------------------------------------------------

// Set before the sender starts by a test that expects it never to reach the
// HUD, so start_sender does not wait for the start-up clear.
bool g_expect_no_hud = false;

// The connection retry times run.sh builds with (HUDLINK_CONNECT_RETRY_MS):
// the first wait, and how long the sender keeps trying.
constexpr int kRetryMs  = HUDLINK_CONNECT_RETRY_MS;
constexpr int kGiveUpMs = 150 * kRetryMs;

void bus_comes_up_late() { g_connect_fails = 4; }

void test_hud_is_reached_after_a_cold_boot()
{
    // Early in a cold boot the service bus may not be up yet.
    CHECK(g_connects == 5);
    show_a_route();
}

void bus_never_comes_up()
{
    g_connect_fails = 1000000;
    g_expect_no_hud = true;
}

void bus_down_while_the_route_starts()
{
    g_connect_fails = 1000000;
    g_expect_no_hud = true;
}

void test_clear_asked_for_before_reaching_the_hud_does_not_wipe_the_route()
{
    // At the start of the session CarPlay said nobody was giving directions,
    // then a route started, all before the sender reached the HUD.
    hud_request_clear();
    route({Man{1, kLeft, "Main St"}, Man{2, kRight, "Oak Ave"}});
    guidance(1, 300);
    g_connect_fails = 0;
    CHECK(wait_shown(HUD_LEFT, "Main St"));
    sleep_ticks(6);
    std::vector<Frame> f = frames();
    for (const Frame &fr : f) CHECK(!is_clear(fr));
    CHECK(last().icon == HUD_LEFT);
}

void test_sender_stops_trying_in_the_end()
{
    usleep((kGiveUpMs + 50 * kRetryMs) * 1000);
    int tried = g_connects;
    CHECK(tried > 5);
    usleep(20 * kRetryMs * 1000);
    CHECK(g_connects == tried);
    CHECK(frame_count() == 0);
}

// ---- Runner --------------------------------------------------------------------

struct Test {
    const char *name;
    void (*fn)();
    void (*before)();   // run before the sender starts, or NULL
};

#define TEST(name) { #name, test_##name, nullptr }
#define TEST_AFTER(before, name) { #name, test_##name, before }
const Test kTests[] = {
    TEST(first_turn_waits_for_its_distance),
    TEST(distance_units),
    TEST(far_maneuver_shows_its_own_distance),
    TEST(new_maneuver_makes_the_hud_redraw),
    TEST(keep_alive_repeats_the_frame),
    TEST(road_name_falls_back_to_the_instruction),
    TEST(icons),
    TEST(clear_on_request_stops_the_keep_alive),
    TEST(same_route_again_after_a_clear),
    TEST(context_entries_before_the_first_turn),
    TEST(long_route_sent_a_few_at_a_time),
    TEST(new_route_soon_after_arriving_does_not_show_the_old_one),
    TEST(missing_maneuvers_are_waited_for_not_skipped),
    TEST(context_entry_completes_the_way_to_the_next_turn),
    TEST(next_maneuver_without_a_distance_is_not_drawn_with_the_old_one),
    TEST(route_without_distances_is_still_drawn),
    TEST(wait_for_a_distance_ends_without_more_messages),
    TEST(maneuver_without_a_distance_is_repeated_and_cleared),
    TEST(maneuver_sent_again_replaces_its_copy),
    TEST(maneuver_named_before_it_arrives_is_shown_with_its_distance),
    TEST(guidance_before_the_list_at_route_start),
    TEST(new_list_waits_for_its_own_guidance),
    TEST(hud_clears_when_the_guidance_lists_no_maneuver),
    TEST(brief_guidance_without_a_maneuver_is_ignored),
    TEST(hud_keeps_the_route_while_the_guidance_pauses),
    TEST(hud_clears_when_the_guidance_goes_quiet_and_comes_back),
    TEST(quiet_after_arriving_forgets_the_route),
    TEST(late_guidance_after_navigation_ended_is_ignored),
    TEST(update_from_before_a_clear_is_not_drawn),
    TEST(failed_clear_is_tried_again),
    TEST(failed_clear_with_nothing_shown_is_not_repeated),
    TEST_AFTER(bus_comes_up_late, hud_is_reached_after_a_cold_boot),
    TEST_AFTER(bus_down_while_the_route_starts,
               clear_asked_for_before_reaching_the_hud_does_not_wipe_the_route),
    TEST_AFTER(bus_never_comes_up, sender_stops_trying_in_the_end),
};

// Starts the sender, as arming navigation does, and waits for its start-up
// clear.
void start_sender()
{
    hud_send_start();
    if (!g_expect_no_hud && !wait_clear()) {
        std::fprintf(stderr, "    the sender did not clear the HUD at start-up\n");
        g_failures++;
    }
}

// Runs one test in a child process. Returns true if it passed.
bool run(const Test &t)
{
    std::fflush(nullptr);
    pid_t pid = fork();
    if (pid < 0) { std::perror("fork"); return false; }
    if (pid == 0) {
        g_logf = std::tmpfile();
        alarm(30);                       // a hung test fails instead of blocking
        if (t.before) t.before();
        start_sender();
        t.fn();
        if (g_failures && g_logf) {
            std::fprintf(stderr, "    bridge log:\n");
            std::rewind(g_logf);
            char line[1024];
            while (std::fgets(line, sizeof(line), g_logf)) std::fprintf(stderr, "      %s", line);
        }
        std::fflush(nullptr);
        // _exit: the sender thread is still running, so the process must not
        // run static destructors.
        _exit(g_failures ? 1 : 0);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    bool ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
    if (WIFSIGNALED(status))
        std::fprintf(stderr, "    killed by signal %d\n", WTERMSIG(status));
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", t.name);
    return ok;
}

} // namespace

int main(int argc, char **argv)
{
    int passed = 0, failed = 0;
    for (const Test &t : kTests) {
        bool wanted = argc < 2;
        for (int i = 1; i < argc; ++i) if (std::strcmp(argv[i], t.name) == 0) wanted = true;
        if (!wanted) continue;
        (run(t) ? passed : failed)++;
    }
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
