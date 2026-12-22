// SPDX-License-Identifier: AGPL-3.0-or-later
//
// HUDLink: CarPlay directions on the Mazda Connect (CMU150) HUD.
// Copyright (C) 2026 KID MIXER-MODER (the original CarPlay -> HUD bridge).
// Copyright (C) 2026 The HUDLink authors (changes since; see AUTHORS).
//
// Part of an AGPL-3.0 work - see NOTICE.md for full attribution.
//
// Decodes Apple's route guidance messages and drives the HUD.
//
// The device manager turns the iPhone's iAP2 route guidance updates into two
// fixed-layout messages, which arrive through the msgrcv() hook:
//
//   0x8059  maneuver  one per maneuver of the current route, 840 bytes
//   0x8058  guidance  route status, 1628 bytes
//
// A route's maneuvers come as a list that starts at index 0 ("start route").
// The iPhone sends the list a few maneuvers at a time as the car goes along
// (two to four at a time in the car's logs), and sends a new list from index
// 0 whenever it recalculates. So a maneuver's index is its position in the
// latest list, not a stable id, and a maneuver sent again with the same index
// replaces the earlier copy. The guidance message carries maneuverList[0],
// the index of the next maneuver (the head), and that is what picks the
// maneuver to show: the head's own maneuver, or, when the head is a context
// entry (see is_context_type) or index 0, the first maneuver after it that
// is not one. Every maneuver from the head up to that one must be buffered:
// if one is missing, as after the HUD was cleared while the iPhone carried on
// with the list, the HUD keeps what it shows rather than skip to a later
// turn, and the maneuver is shown, with the head's distance, as soon as the
// way to it is known.
//
// Maneuver message layout (offsets from the start of the message, found by
// disassembling the ipoddev producer on firmware 74.00.324):
//   +0x1c   u32       validInfo: which optional fields are present
//                     (0x10 road name, 0x800 roundabout junction)
//   +0x20   u32       index << 16
//   +0x24   char[256] maneuverDesc, the instruction text
//   +0x124  u32       length of maneuverDesc
//   +0x128  u32       maneuverType (see below)
//   +0x12c  char[256] afterManeuverRoadName, the road the maneuver leads onto
//   +0x33c  u32       driveSide: 0 right-hand traffic, 1 left-hand traffic
//   +0x340  u32       junctionType: 0 intersection, 1 roundabout
//   +0x344  s16       junctionElementAngle: zero on every roundabout
//                     captured, not used
//   +0x346  s16       junctionElementExitAngle: bearing of the exit taken, in
//                     degrees; 0 straight on, negative left, positive right
//
// Guidance message layout:
//   +0x34c  u32       distance to the next maneuver, in metres
//   +0x458  u16       maneuverList[0], the index of the next maneuver
//   +0x656  u16       number of entries in maneuverList
//
// maneuverType is Apple's iAP2 maneuver type (the same values as
// CPManeuverType):
//   0 NoTurn  1 Left  2 Right  3 Straight  4 UTurn  5 FollowRoad
//   6 EnterRoundabout  7 ExitRoundabout  8 OffRamp  9 OnRamp  10 ArriveEnd
//   11 StartRoute  12 Arrive  13 KeepLeft  14 KeepRight  15-17 Ferry
//   18 StartRouteWithUTurn  19 UTurnAtRoundabout  20/21 Left/RightTurnAtEnd
//   22/23 HighwayOffRampLeft/Right  24/25 ArriveLeft/Right
//   26 UTurnWhenPossible  27 ArriveEndOfDirections
//   28-46 RoundaboutExit1..19  47/48 SharpLeft/Right  49/50 SlightLeft/Right
//   51 ChangeHighway  52/53 ChangeHighwayLeft/Right

#include "patch.h"
#include "hud/hud_send.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <atomic>

namespace {
constexpr uint32_t kMtManeuver      = 0x8059;
constexpr uint32_t kMtGuidance      = 0x8058;
constexpr int      kBurstIdxOff     = 0x20;   // u32: index << 16
constexpr int      kValidInfoOff    = 0x1c;   // u32 validInfo
constexpr int      kManeuverTextOff = 0x24;
constexpr int      kManeuverTextMax = 256;
constexpr int      kManeuverTypeOff = 0x128;  // u32 maneuverType
constexpr int      kRoadNameOff     = 0x12c;  // afterManeuverRoadName
constexpr int      kDriveSideOff    = 0x33c;  // u32 driveSide: 0=RHT, 1=LHT
constexpr int      kJunctionTypeOff = 0x340;  // u32 junctionType: 1=roundabout
constexpr int      kJunctionAngleOff = 0x346; // s16 junctionElementExitAngle
constexpr int      kGuidanceDistOff = 0x34c;  // u32 distance to the next maneuver, metres
constexpr int      kManListOff      = 0x458;  // u16 maneuverList[0]
constexpr int      kManListCntOff   = 0x656;  // u16 maneuverList count

// Turn events and sides as the HUD sender takes them (the Android Auto
// NAVTurnMessage values, see hud_send.h). Event 13, roundabout, picks its
// icon from the exit angle.
constexpr uint32_t EV_DEPART = 1, EV_NAME_CHANGE = 2, EV_SLIGHT = 3, EV_TURN = 4,
                   EV_SHARP = 5, EV_UTURN = 6, EV_ON_RAMP = 7, EV_OFF_RAMP = 8,
                   EV_FORK = 9, EV_MERGE = 10, EV_ROUNDABOUT = 13, EV_STRAIGHT = 14,
                   EV_FERRY = 16, EV_DEST = 19;
constexpr uint32_t SIDE_LEFT = 1, SIDE_RIGHT = 2, SIDE_NONE = 3;

// What was last passed to the HUD sender, to send only changes.
uint32_t g_emit_event  = 0xffffffff;
uint32_t g_emit_side   = 0xffffffff;
int32_t  g_emit_angle  = 0x7fffffff;
int32_t  g_emit_number = 0x7fffffff;
char     g_emit_road[256] = {0};
// Set by the HUD sender after it clears the HUD (see nav_request_reset).
constexpr int kResetKeepRoute = 1, kResetAll = 2;
std::atomic<int> g_nav_reset_req{0};

// Maneuver types that describe the road the car is already on rather than a
// maneuver to show: 0 NoTurn, 5 FollowRoad, 11 StartRoute,
// 18 StartRouteWithUTurn. Index 0 is always such an entry; these can also
// appear later in the list. 3 (Straight) is a real maneuver and is shown.
bool is_context_type(uint32_t m)
{
    return m == 0 || m == 5 || m == 11 || m == 18;
}

struct Maneuver {
    uint32_t event;
    uint32_t side;     // 1=LEFT, 2=RIGHT, 3=unspecified
    int32_t  angle;    // roundabout exit angle in [0, 360); else 0
    int32_t  number;   // roundabout exit number (1..19); else 0
};

// One maneuver of the current list.
struct BufManeuver {
    uint32_t idx;         // its index in the list, matched against the guidance head
    bool     context;     // index 0 or a context entry: kept, never shown
    uint32_t mtype;
    uint32_t validInfo;
    Maneuver mv;
    char     label[256];  // the road name, or the instruction text when Apple
                          // leaves the road name empty
};

// The maneuvers of the current list, in no particular order. A list grows as the drive goes on, since the iPhone sends it a few
// maneuvers at a time. 256 is far more than are ever ahead of the car; when
// the buffer is full, a maneuver the car has passed makes room (see
// buf_slot).
constexpr int kMaxBuf = 256;
BufManeuver g_buf[kMaxBuf];
int         g_buf_count = 0;

// The latest guidance head of the current list, and the distance to it. They
// are kept so that a maneuver that arrives after the guidance message naming
// it is shown at once, with its distance.
uint32_t g_head       = 0;
bool     g_head_valid = false;
int32_t  g_head_disp  = 0;   // the distance, as passed to hud_on_distance()
uint32_t g_head_unit  = 0;   // its unit; 0 while there is none for this head
// A maneuver of the current list has been shown, so the head belongs to it.
bool     g_list_shown = false;
// The latest guidance message listed no maneuver (only for the log).
bool     g_unlisted   = false;
int      g_dist_given = -1;     // the last guidance gave a distance: 1 yes, 0 no (for the log)

// Maps a maneuver type and its junction fields to the HUD's turn event, side
// and angle.
Maneuver classify(uint32_t mtype, uint32_t junctionType,
                  int32_t junctionAngle, uint32_t driveSide)
{
    Maneuver m{EV_STRAIGHT, SIDE_NONE, 0, 0};

    // A roundabout, by maneuver type or by junction type. The HUD sender picks
    // one of 12 roundabout icons from the exit angle.
    bool ra = (junctionType == 1) || mtype == 6 || mtype == 7 || mtype == 19 ||
              (mtype >= 28 && mtype <= 46);
    if (ra) {
        m.event = EV_ROUNDABOUT;
        m.side  = (driveSide == 1) ? SIDE_LEFT : SIDE_RIGHT;   // left- or right-hand traffic icons
        int32_t a = junctionAngle % 360;
        if (a < 0) a += 360;
        if (mtype >= 28 && mtype <= 46) m.number = (int32_t)mtype - 27;  // exit N
        // The exit angle is the bearing of the exit taken (0 = straight on).
        // It is not derived from the exit number, which says nothing about
        // the roundabout's shape.
        m.angle = a;
        return m;
    }

    switch (mtype) {
    case 1:  m.event = EV_TURN;   m.side = SIDE_LEFT;  break;  // LeftTurn
    case 2:  m.event = EV_TURN;   m.side = SIDE_RIGHT; break;  // RightTurn
    case 20: m.event = EV_TURN;   m.side = SIDE_LEFT;  break;  // LeftTurnAtEnd
    case 21: m.event = EV_TURN;   m.side = SIDE_RIGHT; break;  // RightTurnAtEnd
    case 47: m.event = EV_SHARP;  m.side = SIDE_LEFT;  break;  // SharpLeft
    case 48: m.event = EV_SHARP;  m.side = SIDE_RIGHT; break;  // SharpRight
    case 49: m.event = EV_SLIGHT; m.side = SIDE_LEFT;  break;  // SlightLeft
    case 50: m.event = EV_SLIGHT; m.side = SIDE_RIGHT; break;  // SlightRight
    case 13: m.event = EV_FORK;   m.side = SIDE_LEFT;  break;  // KeepLeft  (bear/fork)
    case 14: m.event = EV_FORK;   m.side = SIDE_RIGHT; break;  // KeepRight (bear/fork)
    case 51: m.event = EV_FORK;   m.side = SIDE_NONE;  break;  // ChangeHighway
    case 52: m.event = EV_FORK;   m.side = SIDE_LEFT;  break;  // ChangeHighwayLeft
    case 53: m.event = EV_FORK;   m.side = SIDE_RIGHT; break;  // ChangeHighwayRight
    case 4:  m.event = EV_UTURN;  m.side = (driveSide == 1) ? SIDE_RIGHT : SIDE_LEFT; break; // UTurn
    case 26: m.event = EV_UTURN;  m.side = (driveSide == 1) ? SIDE_RIGHT : SIDE_LEFT; break; // UTurnWhenPossible
    case 8:  m.event = EV_OFF_RAMP; m.side = SIDE_NONE;  break; // OffRamp
    case 22: m.event = EV_OFF_RAMP; m.side = SIDE_LEFT;  break; // HighwayOffRampLeft
    case 23: m.event = EV_OFF_RAMP; m.side = SIDE_RIGHT; break; // HighwayOffRampRight
    case 9:  m.event = EV_ON_RAMP;  m.side = SIDE_NONE;  break; // OnRamp
    case 15: case 16: case 17: m.event = EV_FERRY; m.side = SIDE_NONE; break; // Ferry
    case 10: case 12: case 27:  m.event = EV_DEST; m.side = SIDE_NONE;  break; // Arrive*
    case 24: m.event = EV_DEST; m.side = SIDE_LEFT;  break;  // ArriveDestinationLeft
    case 25: m.event = EV_DEST; m.side = SIDE_RIGHT; break;  // ArriveDestinationRight
    // 3 Straight, the context types and anything unknown show straight on.
    default: m.event = EV_STRAIGHT; m.side = SIDE_NONE; break;
    }
    return m;
}

const char *read_str(const uint8_t *b, long n, int off, char *out, int outsz)
{
    int k = 0;
    if (off < 0) { out[0] = '\0'; return out; }
    for (; (long)(off + k) < n && k < outsz - 1 && b[off + k]; ++k) out[k] = (char)b[off + k];
    out[k] = '\0';
    return out;
}

uint32_t read_u32(const uint8_t *b, long n, int off)
{
    if (off < 0 || (long)(off + 4) > n) return 0;
    return *reinterpret_cast<const uint32_t *>(b + off);
}
int32_t read_s16(const uint8_t *b, long n, int off)
{
    if (off < 0 || (long)(off + 2) > n) return 0;
    return *reinterpret_cast<const int16_t *>(b + off);
}
uint32_t read_u16(const uint8_t *b, long n, int off)
{
    if (off < 0 || (long)(off + 2) > n) return 0;
    return *reinterpret_cast<const uint16_t *>(b + off);
}

// The position in g_buf of the maneuver with this index, or -1.
int buf_find(uint32_t idx)
{
    for (int i = 0; i < g_buf_count; ++i) if (g_buf[i].idx == idx) return i;
    return -1;
}

// Where to store the maneuver with this index: over an earlier copy of it, in
// a free slot, or, when the buffer is full, over the lowest index if the car
// has passed it. Returns -1 if there is no room.
int buf_slot(uint32_t idx)
{
    int i = buf_find(idx);
    if (i >= 0) return i;
    if (g_buf_count < kMaxBuf) return g_buf_count++;
    int low = 0;
    for (int k = 1; k < g_buf_count; ++k) if (g_buf[k].idx < g_buf[low].idx) low = k;
    return (g_head_valid && g_buf[low].idx < g_head) ? low : -1;
}

// The maneuver to show for a guidance head: the head's own, or, when the
// head is index 0 or a context entry (a route can start with one or two), the
// first maneuver after it that is not one. Returns its position in g_buf, or
// -1 if a maneuver on the way to it is not buffered yet: one that is
// missing could be the next turn.
int select_by_head(uint32_t head)
{
    uint32_t idx = head;
    for (int n = 0; n < g_buf_count; ++n, ++idx) {
        int i = buf_find(idx);
        if (i < 0) return -1;
        if (!g_buf[i].context) return i;
    }
    return -1;
}

// Passes g_buf[sel] to the HUD sender if it differs from what was last
// passed.
void emit_selection(int sel)
{
    const BufManeuver &im = g_buf[sel];
    if (im.mv.event == g_emit_event && im.mv.side == g_emit_side &&
        im.mv.angle == g_emit_angle && im.mv.number == g_emit_number &&
        strcmp(im.label, g_emit_road) == 0) {
        return;
    }
    g_emit_event = im.mv.event; g_emit_side = im.mv.side;
    g_emit_angle = im.mv.angle; g_emit_number = im.mv.number;
    strncpy(g_emit_road, im.label, sizeof(g_emit_road) - 1);
    g_emit_road[sizeof(g_emit_road) - 1] = '\0';
    LOGD("nav HUD: idx=%u type=%u vi=0x%x event=%u side=%u angle=%d number=%d road=\"%s\"",
         im.idx, im.mtype, im.validInfo, im.mv.event, im.mv.side, im.mv.angle,
         im.mv.number, im.label);
    hud_on_status(1);
    hud_on_next_turn(im.label[0] ? im.label : " ",
                     im.mv.side, im.mv.event, im.mv.angle, im.mv.number);
}

// Shows the maneuver for the current head, with the head's distance, once it
// is buffered. Until then the HUD keeps what it shows. A head with no
// distance yet passes on none, so its maneuver waits for its own instead of
// being drawn with the previous one's.
void show_head(void)
{
    if (!g_head_valid) return;
    int sel = select_by_head(g_head);
    if (sel < 0) return;
    g_list_shown = true;
    emit_selection(sel);
    hud_on_distance(g_head_unit ? g_head_disp : 0, g_head_unit);
}

// The farthest distance shown, 5,000 km. The HUD frame holds up to 6,553.5
// in its unit (see send_one in hud/hud_send.cpp).
constexpr int32_t kMaxDistance = 5000000;

// Converts a guidance distance in metres to what the HUD sender takes: the
// value to show times 1000, in an Android Auto unit (see hud_on_distance).
// Returns false for a distance that is not shown.
bool display_distance(int32_t dist, int32_t &disp, uint32_t &unit)
{
    if (dist <= 0 || dist > kMaxDistance) return false;
#if HUDLINK_IMPERIAL
    // Feet, to the nearest 10, below 0.1 mile; miles, to one decimal place,
    // from there on.
    if (dist < 161) {
        // 1 m = 3.28084 ft
        int32_t ft = (int32_t)(((int64_t)dist * 328084 + 500000) / 1000000) * 10;
        if (ft < 10) ft = 10;
        unit = 6; disp = ft * 1000;                         // feet
    } else {
        // 0.1 mi = 160.9344 m
        int32_t tenths = (int32_t)(((int64_t)dist * 10000 + 804672) / 1609344);
        if (tenths < 1) tenths = 1;
        unit = 5; disp = tenths * 100;                      // miles
    }
#else
    // Metres below 1 km, kilometres from there on.
    if (dist < 1000) { unit = 1; disp = dist * 1000; }  // metres
    else             { unit = 3; disp = dist;        }  // kilometres
#endif
    return true;
}
} // namespace

// Called by the HUD sender after it clears the HUD. Without a reset, a route
// started again would begin with the maneuver last passed on, which would be
// dropped as unchanged and leave the HUD blank. With keep_route, the route
// may carry on (the guidance only went quiet), so its maneuvers and head are
// kept, and the next guidance message shows it again; otherwise they are
// forgotten too. The state belongs to the msgrcv thread, so this only sets a
// flag and nav_on_devmgr_msg resets it.
extern "C" void nav_request_reset(bool keep_route)
{
    const int want = keep_route ? kResetKeepRoute : kResetAll;
    int cur = g_nav_reset_req.load(std::memory_order_relaxed);
    while (cur < want &&
           !g_nav_reset_req.compare_exchange_weak(cur, want, std::memory_order_release,
                                                  std::memory_order_relaxed)) {
    }
}

extern "C" void nav_on_devmgr_msg(const void *msgp, long n)
{
    if (!msgp || n < (kManeuverTextOff + 4)) return;
    // This runs on the device manager's receive thread. An exception that
    // reached the OEM code would end in std::terminate() and take CarPlay
    // down, so none may leave. The decoder does not throw today.
    try {
    const uint8_t *b = static_cast<const uint8_t *>(msgp);
    uint32_t mt = (*reinterpret_cast<const uint32_t *>(b)) & 0xffff;

    // The HUD was cleared: forget what was last passed on and, unless the
    // route may carry on, the route itself.
    const int reset = g_nav_reset_req.exchange(0, std::memory_order_acquire);
    if (reset == kResetAll) {
        g_buf_count = 0; g_head_valid = false; g_head_unit = 0; g_list_shown = false;
    }
    if (reset) {
        g_emit_event = 0xffffffff; g_emit_side = 0xffffffff;
        g_emit_angle = 0x7fffffff; g_emit_number = 0x7fffffff;
        g_emit_road[0] = '\0';
        // Empty the sender's snapshot too, distance included, so nothing of
        // the cleared maneuver can be drawn again and the next maneuver waits
        // for its own distance.
        hud_on_reset();
    }

    if (mt == kMtManeuver) {
        uint32_t idx       = read_u32(b, n, kBurstIdxOff) >> 16;
        uint32_t mtype     = read_u32(b, n, kManeuverTypeOff);
        uint32_t validInfo = read_u32(b, n, kValidInfoOff);
        uint32_t driveSide = read_u32(b, n, kDriveSideOff);
        uint32_t junction  = read_u32(b, n, kJunctionTypeOff);
        int32_t  jAngle    = read_s16(b, n, kJunctionAngleOff);
        char     road[256];
        read_str(b, n, kRoadNameOff, road, sizeof(road));
        char     text[kManeuverTextMax + 1];
        read_str(b, n, kManeuverTextOff, text, sizeof(text));
        Maneuver mv = classify(mtype, junction, jAngle, driveSide);
        // Index 0 and context entries are buffered too, but never shown.
        const bool shown = idx != 0 && !is_context_type(mtype);

        LOGD("nav MAN idx=%u type=%u vi=0x%x jt=%u jAng=%d ev=%u side=%u ang=%d num=%d "
             "desc=\"%s\" road=\"%s\"%s",
             idx, mtype, validInfo, junction, jAngle, mv.event, mv.side, mv.angle, mv.number,
             text, road, shown ? "" : " (not shown)");

        // Index 0 starts a new list. Its indexes are positions in the new
        // list, so the old list's maneuvers no longer apply, and neither does
        // a head that has picked one of them: the HUD then keeps what it shows
        // until the new list's guidance names its next maneuver. A head that
        // has picked nothing yet can be the new list's own, sent just before
        // it, as at the start of a route, and is kept.
        if (idx == 0) {
            g_buf_count = 0;
            if (g_list_shown) {
                g_head_valid = false;
                g_head_unit = 0;
            }
            g_list_shown = false;
        }
        int i = buf_slot(idx);
        if (i < 0) { LOGW("nav: no room for maneuver %u", idx); return; }
        BufManeuver &e = g_buf[i];
        e.idx = idx; e.context = !shown;
        e.mtype = mtype; e.validInfo = validInfo; e.mv = mv;
        // The road name of this maneuver, never of a later one. Apple leaves
        // it empty for many turns; show the instruction text then.
        strncpy(e.label, road[0] ? road : text, sizeof(e.label) - 1);
        e.label[sizeof(e.label) - 1] = '\0';

        show_head();

    } else if (mt == kMtGuidance) {
        // maneuverList[0] is the index of the next maneuver.
        uint32_t cnt = read_u16(b, n, kManListCntOff);
        hud_on_guidance(cnt);
        if (cnt == 0) {
            // No maneuver: the HUD sender clears the HUD if this lasts.
            if (!g_unlisted) LOGD("nav GUIDE listed=0");
            g_unlisted = true;
            return;
        }
        g_unlisted = false;
        uint32_t head = read_u16(b, n, kManListOff);
        if (!g_head_valid || head != g_head) {
            // Within a list the head only moves forward. A lower one after a
            // maneuver was shown belongs to a new list whose maneuvers have
            // not come yet, as when a route starts soon after the last one
            // ended: the old maneuvers would be wrong for it.
            if (g_head_valid && head < g_head && g_list_shown) {
                LOGD("nav GUIDE head %u -> %u: a new list", g_head, head);
                g_buf_count = 0;
                g_list_shown = false;
            }
            g_head = head;
            g_head_valid = true;
            g_head_unit = 0;
            LOGD("nav GUIDE head=%u listed=%u", head, cnt);
        }
        int32_t  disp;
        uint32_t unit;
        const int32_t metres = (int32_t)read_u32(b, n, kGuidanceDistOff);
        const bool given = display_distance(metres, disp, unit);
        if (given) {
            g_head_disp = disp;
            g_head_unit = unit;
        }
        if ((given ? 1 : 0) != g_dist_given) {
            LOGD("nav GUIDE distance %s (%d m, head %u)", given ? "given" : "none", metres, head);
            g_dist_given = given ? 1 : 0;
        }
        show_head();
    }
    } catch (...) {
        LOGE("nav: nav_on_devmgr_msg exception swallowed — event dropped (no OEM-thread escape)");
    }
}
