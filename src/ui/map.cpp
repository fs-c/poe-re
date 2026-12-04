#include "ui/ui.hpp"
#include "ui/widgets.hpp"

#include "game/grid.hpp"

#include "imgui.h"
#include "imgui_internal.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <memory>
#include <optional>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace poe::ui {
namespace {

// Zoom as a multiple of the zoom that fits the area, and the most pixels a
// cell may take.
constexpr sim::Limits<float> kZoomFit{0.25f, 64.0f};
constexpr float kMaxCellPx = 24.0f;

ImU32 poi_color(MapPoiKind kind) {
    switch (kind) {
        case MapPoiKind::Exit:
            return IM_COL32(255, 140, 30, 255);
        case MapPoiKind::Portal:
            return IM_COL32(160, 120, 255, 255);
        case MapPoiKind::Waypoint:
            return IM_COL32(70, 160, 255, 255);
        case MapPoiKind::Strongbox:
            return IM_COL32(230, 180, 50, 255);
        case MapPoiKind::Shrine:
            return IM_COL32(80, 220, 160, 255);
        case MapPoiKind::Stash:
            return IM_COL32(196, 150, 90, 255);
        case MapPoiKind::Boss:
            return IM_COL32(255, 60, 60, 255);
        case MapPoiKind::League:
            return IM_COL32(120, 170, 255, 255);
        case MapPoiKind::Chest:
            return IM_COL32(210, 190, 130, 255);
        case MapPoiKind::Heist:
            return IM_COL32(200, 120, 70, 255);
        case MapPoiKind::Essence:
            return IM_COL32(150, 110, 230, 255);
        case MapPoiKind::Npc:
            return IM_COL32(240, 240, 160, 255);
        case MapPoiKind::Quest:
            return IM_COL32(120, 230, 90, 255);
        case MapPoiKind::Lore:
            return IM_COL32(170, 215, 215, 255);
    }
    return IM_COL32(120, 170, 255, 255);
}

// POIs told apart by a symbol of their own rather than a dot and a label: by
// kind, and some League POIs by their icon: an augury encounter, a breach's
// stabiliser ("Breach"), a blight pump ("BlightCore"), a monster the minimap
// marks ("BlightMonster", the breach's monsters too), and an abyss: a trail of
// cracks ("AbyssCrack…", an entity every ~12 cells) ending in pits
// ("AbyssPit…").
enum class Symbol : std::uint8_t {
    Dot, Exit, Waypoint, Boss, Augury, Rift, Pump, Monster, Crack, Pit
};

Symbol poi_symbol(MapPoiKind kind, std::string_view icon) {
    switch (kind) {
        case MapPoiKind::Exit:
            return Symbol::Exit;
        case MapPoiKind::Waypoint:
            return Symbol::Waypoint;
        case MapPoiKind::Boss:
            return Symbol::Boss;
        case MapPoiKind::League:
            if (icon == "AuguryEncounter") {
                return Symbol::Augury;
            }
            if (icon == "Breach") {
                return Symbol::Rift;
            }
            if (icon == "BlightCore") {
                return Symbol::Pump;
            }
            if (icon.starts_with("AbyssCrack")) {
                return Symbol::Crack;
            }
            if (icon.starts_with("AbyssPit")) {
                return Symbol::Pit;
            }
            return icon == "BlightMonster" ? Symbol::Monster : Symbol::Dot;
        default:
            return Symbol::Dot;
    }
}

ImU32 poi_color(MapPoiKind kind, std::string_view icon) {
    switch (poi_symbol(kind, icon)) {
        case Symbol::Augury:
            return IM_COL32(255, 60, 60, 255);
        case Symbol::Rift:
            return IM_COL32(200, 90, 255, 255);
        case Symbol::Pump:
            return IM_COL32(170, 220, 60, 255);
        case Symbol::Monster:
            return IM_COL32(200, 90, 255, 170);
        case Symbol::Crack:
        case Symbol::Pit:
            return IM_COL32(80, 210, 150, 255);
        default:
            return poi_color(kind);
    }
}

// A symbol, r about a dot's radius: an exit is a triangle, a waypoint a ring
// with a triangle inside, a boss a spiked star, an augury encounter an eye, a
// breach a disc split by a crack, a blight pump a ring about a core, a monster
// a small dot, an abyss crack a smaller one (map_cracks joins them), an abyss
// pit a dark hole in a ring. Hollow when the game does not show it yet.
void draw_symbol(ImDrawList* dl, Symbol symbol, ImVec2 p, float r, ImU32 color, bool hollow) {
    constexpr ImU32 kEdge = IM_COL32(0, 0, 0, 200);
    const auto triangle = [&](float R, bool filled) {
        const ImVec2 a(p.x, p.y - R);
        const ImVec2 b(p.x - 0.866f * R, p.y + 0.5f * R);
        const ImVec2 c(p.x + 0.866f * R, p.y + 0.5f * R);
        if (filled) {
            dl->AddTriangleFilled(a, b, c, color);
            dl->AddTriangle(a, b, c, kEdge, 1.0f);
        } else {
            dl->AddTriangle(a, b, c, color, 1.5f);
        }
    };
    switch (symbol) {
        case Symbol::Dot:
            break;
        case Symbol::Exit:
            triangle(r * 3.6f, !hollow);
            break;
        case Symbol::Waypoint: {
            const float R = r * 3.2f;
            dl->AddCircle(p, R + 1.0f, kEdge, 20, 1.0f);
            dl->AddCircle(p, R, color, 20, 2.0f);
            triangle(R * 0.55f, !hollow);
            break;
        }
        case Symbol::Boss: {
            // Eight spikes, filled as a fan from the centre (the star is not
            // convex).
            constexpr int kSpikes = 8;
            const float R = r * 3.8f;
            ImVec2 pts[kSpikes * 2];
            for (int i = 0; i < kSpikes * 2; ++i) {
                const float a = static_cast<float>(i) * 3.14159265f / kSpikes - 1.5707963f;
                const float d = i % 2 == 0 ? R : R * 0.45f;
                pts[i] = ImVec2(p.x + std::cos(a) * d, p.y + std::sin(a) * d);
            }
            if (!hollow) {
                for (int i = 0; i < kSpikes * 2; ++i) {
                    dl->AddTriangleFilled(p, pts[i], pts[(i + 1) % (kSpikes * 2)], color);
                }
            }
            dl->AddPolyline(pts, kSpikes * 2, hollow ? color : kEdge, ImDrawFlags_Closed,
                            hollow ? 1.5f : 1.0f);
            break;
        }
        case Symbol::Augury: {
            // An almond of two arcs with a dark pupil.
            const float R = r * 3.6f;
            const float h = R * 0.5f;
            const auto almond = [&] {
                dl->PathLineTo(ImVec2(p.x - R, p.y));
                dl->PathBezierQuadraticCurveTo(ImVec2(p.x, p.y - 2.0f * h), ImVec2(p.x + R, p.y));
                dl->PathBezierQuadraticCurveTo(ImVec2(p.x, p.y + 2.0f * h), ImVec2(p.x - R, p.y));
            };
            if (hollow) {
                almond();
                dl->PathStroke(color, ImDrawFlags_Closed, 1.5f);
                dl->AddCircle(p, h * 0.55f, color, 12, 1.5f);
            } else {
                almond();
                dl->PathFillConvex(color);
                almond();
                dl->PathStroke(kEdge, ImDrawFlags_Closed, 1.0f);
                dl->AddCircleFilled(p, h * 0.55f, IM_COL32(20, 0, 0, 255), 12);
            }
            break;
        }
        case Symbol::Rift: {
            const float R = r * 3.2f;
            constexpr float kCrack[][2] = {
                {0.05f, -0.85f}, {-0.25f, -0.3f}, {0.2f, 0.05f}, {-0.15f, 0.45f}, {0.05f, 0.85f}};
            ImVec2 crack[std::size(kCrack)];
            for (std::size_t i = 0; i < std::size(kCrack); ++i) {
                crack[i] = ImVec2(p.x + kCrack[i][0] * R, p.y + kCrack[i][1] * R);
            }
            if (hollow) {
                dl->AddCircle(p, R, color, 20, 1.5f);
                dl->AddPolyline(crack, static_cast<int>(std::size(crack)), color,
                                ImDrawFlags_None, 1.5f);
            } else {
                dl->AddCircleFilled(p, R, color, 20);
                dl->AddCircle(p, R, kEdge, 20, 1.0f);
                dl->AddPolyline(crack, static_cast<int>(std::size(crack)),
                                IM_COL32(25, 0, 40, 255), ImDrawFlags_None, 2.0f);
            }
            break;
        }
        case Symbol::Pump: {
            const float R = r * 3.2f;
            dl->AddCircle(p, R + 1.0f, kEdge, 20, 1.0f);
            dl->AddCircle(p, R, color, 20, 2.0f);
            if (hollow) {
                dl->AddCircle(p, R * 0.45f, color, 12, 1.5f);
            } else {
                dl->AddCircleFilled(p, R * 0.45f, color, 12);
                dl->AddCircle(p, R * 0.45f, kEdge, 12, 1.0f);
            }
            break;
        }
        case Symbol::Monster:
            if (hollow) {
                dl->AddCircle(p, r * 0.8f, color, 8, 1.0f);
            } else {
                dl->AddCircleFilled(p, r * 0.8f, color, 8);
            }
            break;
        case Symbol::Crack:
            dl->AddCircleFilled(p, r * 0.5f, color, 8);
            break;
        case Symbol::Pit: {
            const float R = r * 2.8f;
            if (!hollow) {
                dl->AddCircleFilled(p, R, IM_COL32(10, 30, 20, 230), 20);
            }
            dl->AddCircle(p, R + 1.0f, kEdge, 20, 1.0f);
            dl->AddCircle(p, R, color, 20, hollow ? 1.5f : 2.0f);
            break;
        }
    }
}


// League POIs by their icon (e.g. "AuguryEncounter"), the rest by kind.
const char* poi_label(const MapPoi& poi) {
    return poi.kind == MapPoiKind::League && !poi.icon.empty() ? poi.icon.c_str()
                                                               : poi_name(poi.kind);
}

ImU32 with_alpha(int rgb, float alpha) {
    return IM_COL32((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF,
                    static_cast<int>(std::clamp(alpha, 0.0f, 1.0f) * 255.0f + 0.5f));
}

// ---- Status ---------------------------------------------------------------

// Auto-play's state on the left, its progress on the right.
struct Status {
    char state[128] = "";
    char progress[96] = "";
    ImU32 color = IM_COL32(150, 150, 150, 255);
};

Status status_of(const sim::ExploreSnapshot& explore, const sim::PilotSnapshot& pilot) {
    Status s;
    if (explore.running && explore.manual_left_s > 0.0f) {
        std::snprintf(s.state, sizeof(s.state), "manual · resumes in %.1fs",
                      explore.manual_left_s);
        s.color = IM_COL32(120, 200, 240, 255);
    } else if (explore.running && pilot.mode != sim::PilotMode::Route) {
        std::snprintf(s.state, sizeof(s.state), "%s%s%s", sim::pilot_mode_name(pilot.mode),
                      pilot.note.empty() ? "" : " · ", pilot.note.c_str());
        s.color = IM_COL32(240, 110, 90, 255);
    } else if (explore.running) {
        std::snprintf(s.state, sizeof(s.state), "%s · %s", explore.note.c_str(),
                      pilot.note.c_str());
        s.color = IM_COL32(255, 210, 70, 255);
    } else if (explore.done) {
        std::snprintf(s.state, sizeof(s.state), "explored");
        s.color = IM_COL32(120, 220, 120, 255);
    } else {
        std::snprintf(s.state, sizeof(s.state), "auto-play off · F9%s%s",
                      explore.note.empty() ? "" : " · ", explore.note.c_str());
    }
    int n = 0;
    const auto amount = [](float v, char* out, std::size_t size) {
        std::snprintf(out, size, v >= 1000.0f ? "%.1fk" : "%.0f",
                      v >= 1000.0f ? v / 1000.0f : v);
    };
    if (explore.running) {
        // Damage dealt to the focus now, the average learned from kills, and
        // what comes in.
        char now_dps[16];
        char avg_dps[16];
        amount(pilot.focus ? pilot.focus->dps : 0.0f, now_dps, sizeof(now_dps));
        amount(pilot.dps, avg_dps, sizeof(avg_dps));
        n += std::snprintf(s.progress, sizeof(s.progress), "dps %s (avg %s) · hit %.0f%%/s · ",
                           now_dps, avg_dps, pilot.danger * 100.0f);
    }
    if (const int seen = explore.covered + explore.open_left; seen > 0) {
        const auto rest = sizeof(s.progress) - static_cast<std::size_t>(n);
        if (explore.stop_current > 0) {
            std::snprintf(s.progress + n, rest, "stop %d/%d · %d%%", explore.stop_current,
                          explore.stop_total, explore.covered * 100 / seen);
        } else {
            std::snprintf(s.progress + n, rest, "%d%%", explore.covered * 100 / seen);
        }
    }
    return s;
}

void draw_status(ImDrawList* dl, const Status& s, ImVec2 min, ImVec2 max) {
    dl->AddRectFilled(min, max, IM_COL32(8, 8, 10, 200));
    const float right = ImGui::CalcTextSize(s.progress).x;
    const float y = min.y + 2.0f;
    dl->PushClipRect(min, ImVec2(max.x - right - 12.0f, max.y), true);
    dl->AddText(ImVec2(min.x + 6.0f, y), s.color, s.state);
    dl->PopClipRect();
    dl->AddText(ImVec2(max.x - right - 6.0f, y), IM_COL32(220, 220, 220, 230), s.progress);
}

// ---- Terrain --------------------------------------------------------------

// Level L draws blocks of 2^L cells a side, each as deep as its deepest cell,
// so narrow passages stay open when zoomed out.
constexpr int kMaxTerrainLevel = 5;

struct Blocks {
    int step = 1;
    int cols = 0;
    int rows = 0;
    std::vector<std::uint8_t> nibble;

    [[nodiscard]] std::uint8_t at(int x, int y) const {
        if (x < 0 || y < 0 || x >= cols || y >= rows) {
            return 0;
        }
        return nibble[static_cast<std::size_t>(y) * static_cast<std::size_t>(cols) +
                      static_cast<std::size_t>(x)];
    }
};

Blocks blocks(const WalkMap& walk, int level) {
    Blocks b;
    b.step = 1 << level;
    b.cols = (walk.width + b.step - 1) / b.step;
    b.rows = (walk.height + b.step - 1) / b.step;
    b.nibble.assign(static_cast<std::size_t>(b.cols) * static_cast<std::size_t>(b.rows), 0);
    for (int y = 0; y < walk.height; ++y) {
        auto* row = &b.nibble[static_cast<std::size_t>(y / b.step) *
                              static_cast<std::size_t>(b.cols)];
        for (int x = 0; x < walk.width; ++x) {
            auto& n = row[x / b.step];
            n = (std::max)(n, walk.nibble(x, y));
        }
    }
    return b;
}

// Walkable terrain as axis-aligned rectangles of one nibble class, merged
// across rows.
struct TerrainRect {
    std::int32_t x;
    std::int32_t y;
    std::int32_t w;
    std::int32_t h;
    std::uint8_t n;
};

std::vector<TerrainRect> fill_mesh(const Blocks& b) {
    std::vector<TerrainRect> mesh;
    const int step = b.step;
    // Indices into mesh of the rectangles still growing from the row above.
    std::vector<std::size_t> open;
    std::vector<std::size_t> next;
    for (int cy = 0; cy < b.rows; ++cy) {
        next.clear();
        std::size_t o = 0;
        int cx = 0;
        while (cx < b.cols) {
            const std::uint8_t n = b.at(cx, cy);
            int end = cx + 1;
            while (end < b.cols && b.at(end, cy) == n) {
                ++end;
            }
            if (n != 0) {
                while (o < open.size() && mesh[open[o]].x < cx * step) {
                    ++o;
                }
                if (o < open.size() && mesh[open[o]].x == cx * step &&
                    mesh[open[o]].w == (end - cx) * step && mesh[open[o]].n == n) {
                    mesh[open[o]].h += step;
                    next.push_back(open[o]);
                } else {
                    mesh.push_back({cx * step, cy * step, (end - cx) * step, step, n});
                    next.push_back(mesh.size() - 1);
                }
            }
            cx = end;
        }
        open.swap(next);
    }
    return mesh;
}

// A closed outline of walkable terrain, in grid coordinates.
struct Contour {
    std::vector<ImVec2> pts;
    float x0;
    float y0;
    float x1;
    float y1;
};

struct HalfPoint {
    int x;
    int y;
    bool operator==(const HalfPoint&) const = default;
};

// Douglas-Peucker over pts[first..last]: marks the points to keep.
void simplify(const std::vector<HalfPoint>& pts, std::size_t first, std::size_t last,
              float eps, std::vector<bool>& keep) {
    std::vector<std::pair<std::size_t, std::size_t>> todo{{first, last}};
    while (!todo.empty()) {
        const auto [a, b] = todo.back();
        todo.pop_back();
        if (b <= a + 1) {
            continue;
        }
        const float ax = static_cast<float>(pts[a].x);
        const float ay = static_cast<float>(pts[a].y);
        const float dx = static_cast<float>(pts[b % pts.size()].x) - ax;
        const float dy = static_cast<float>(pts[b % pts.size()].y) - ay;
        const float len = std::sqrt(dx * dx + dy * dy);
        float worst = -1.0f;
        std::size_t at = a;
        for (std::size_t i = a + 1; i < b; ++i) {
            const float px = static_cast<float>(pts[i].x) - ax;
            const float py = static_cast<float>(pts[i].y) - ay;
            const float d = len > 0.0f ? std::abs(px * dy - py * dx) / len
                                       : std::sqrt(px * px + py * py);
            if (d > worst) {
                worst = d;
                at = i;
            }
        }
        if (worst > eps) {
            keep[at] = true;
            todo.push_back({a, at});
            todo.push_back({at, b});
        }
    }
}

// The walls: marching squares over the blocks' centres (walkable where the
// nibble is not 0), chained into closed loops and straightened to within
// 0.6 blocks. Points are kept in half blocks while tracing: block i's centre
// is 2i+1, the edge between blocks i and i+1 is 2i+2.
std::vector<Contour> wall_contours(const Blocks& b) {
    struct Seg {
        HalfPoint a;
        HalfPoint b;
    };
    std::vector<Seg> segs;
    for (int y = -1; y < b.rows; ++y) {
        for (int x = -1; x < b.cols; ++x) {
            // Corners counter-clockwise from (x, y); edge i runs from corner
            // i to corner i + 1.
            const bool c[4] = {b.at(x, y) != 0, b.at(x + 1, y) != 0,
                               b.at(x + 1, y + 1) != 0, b.at(x, y + 1) != 0};
            const HalfPoint e[4] = {{2 * x + 2, 2 * y + 1},
                                    {2 * x + 3, 2 * y + 2},
                                    {2 * x + 2, 2 * y + 3},
                                    {2 * x + 1, 2 * y + 2}};
            int crossed[4];
            int n = 0;
            for (int i = 0; i < 4; ++i) {
                if (c[i] != c[(i + 1) % 4]) {
                    crossed[n++] = i;
                }
            }
            if (n == 2) {
                segs.push_back({e[crossed[0]], e[crossed[1]]});
            } else if (n == 4) {
                // Diagonal: the walkable corners stay joined, the others are
                // cut off.
                if (c[0]) {
                    segs.push_back({e[0], e[1]});
                    segs.push_back({e[2], e[3]});
                } else {
                    segs.push_back({e[3], e[0]});
                    segs.push_back({e[1], e[2]});
                }
            }
        }
    }

    // Every point has exactly two segments: the grid is closed by 0 outside.
    const auto key = [](HalfPoint p) {
        return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(p.x + 4)) << 32) |
               static_cast<std::uint32_t>(p.y + 4);
    };
    std::unordered_map<std::uint64_t, std::array<int, 2>> at;
    at.reserve(segs.size() * 2);
    for (int i = 0; i < static_cast<int>(segs.size()); ++i) {
        for (const HalfPoint p : {segs[static_cast<std::size_t>(i)].a,
                                  segs[static_cast<std::size_t>(i)].b}) {
            auto [it, fresh] = at.try_emplace(key(p), std::array<int, 2>{i, -1});
            if (!fresh) {
                it->second[1] = i;
            }
        }
    }

    std::vector<Contour> out;
    std::vector<bool> used(segs.size(), false);
    std::vector<HalfPoint> loop;
    std::vector<bool> keep;
    const float half = static_cast<float>(b.step) * 0.5f;
    for (std::size_t s = 0; s < segs.size(); ++s) {
        if (used[s]) {
            continue;
        }
        used[s] = true;
        loop.assign({segs[s].a, segs[s].b});
        int prev = static_cast<int>(s);
        for (;;) {
            const auto& pair = at[key(loop.back())];
            const int next = pair[0] == prev ? pair[1] : pair[0];
            if (next < 0 || used[static_cast<std::size_t>(next)]) {
                break;
            }
            used[static_cast<std::size_t>(next)] = true;
            const Seg& g = segs[static_cast<std::size_t>(next)];
            const HalfPoint other = g.a == loop.back() ? g.b : g.a;
            if (other == loop.front()) {
                break;
            }
            loop.push_back(other);
            prev = next;
        }
        if (loop.size() < 3) {
            continue;
        }
        // Split the loop at its point farthest from the first, so both halves
        // are open runs.
        std::size_t far = 0;
        int far_d = -1;
        for (std::size_t i = 1; i < loop.size(); ++i) {
            const int dx = loop[i].x - loop[0].x;
            const int dy = loop[i].y - loop[0].y;
            if (dx * dx + dy * dy > far_d) {
                far_d = dx * dx + dy * dy;
                far = i;
            }
        }
        keep.assign(loop.size(), false);
        keep[0] = true;
        keep[far] = true;
        simplify(loop, 0, far, 1.2f, keep);
        simplify(loop, far, loop.size(), 1.2f, keep);
        Contour c{{}, 1e9f, 1e9f, -1e9f, -1e9f};
        for (std::size_t i = 0; i < loop.size(); ++i) {
            if (!keep[i]) {
                continue;
            }
            const ImVec2 p(static_cast<float>(loop[i].x) * half,
                           static_cast<float>(loop[i].y) * half);
            c.pts.push_back(p);
            c.x0 = (std::min)(c.x0, p.x);
            c.y0 = (std::min)(c.y0, p.y);
            c.x1 = (std::max)(c.x1, p.x);
            c.y1 = (std::max)(c.y1, p.y);
        }
        if (c.pts.size() >= 3) {
            out.push_back(std::move(c));
        }
    }
    return out;
}

// The meshes of one walk map, built per level as they are first drawn. The
// map is re-read periodically; they are only rebuilt when it changed.
struct Terrain {
    std::shared_ptr<const WalkMap> walk;
    std::optional<std::vector<TerrainRect>> fill[kMaxTerrainLevel + 1];
    // At full detail: straightened, the loops of a whole area are a few
    // thousand points.
    std::optional<std::vector<Contour>> walls;

    const std::vector<TerrainRect>& fill_at(int level) {
        if (!fill[level]) {
            fill[level] = fill_mesh(blocks(*walk, level));
        }
        return *fill[level];
    }
    const std::vector<Contour>& wall_loops() {
        if (!walls) {
            walls = wall_contours(blocks(*walk, 0));
        }
        return *walls;
    }
};

Terrain& terrain_of(const std::shared_ptr<const WalkMap>& walk) {
    static Terrain t;
    if (t.walk != walk) {
        if (!t.walk || t.walk->width != walk->width || t.walk->height != walk->height ||
            t.walk->packed != walk->packed) {
            t = Terrain{};
        }
        t.walk = walk;
    }
    return t;
}

// The coarsest fill level whose blocks are still more than a pixel wide.
int fill_level(float zoom) {
    int level = 0;
    while (level < kMaxTerrainLevel && static_cast<float>(2 << level) * zoom <= 2.0f) {
        ++level;
    }
    return level;
}

// ---- View -----------------------------------------------------------------

// Grid to screen: anchor + zoom * m * (grid - centre), screen y down.
struct Xform {
    ImVec2 anchor;
    float cx = 0.0f;
    float cy = 0.0f;
    float zoom = 1.0f;
    std::array<float, 4> m{1.0f, 0.0f, 0.0f, -1.0f};

    [[nodiscard]] ImVec2 to_screen(float gx, float gy) const {
        const float dx = gx - cx;
        const float dy = gy - cy;
        return {anchor.x + (m[0] * dx + m[1] * dy) * zoom,
                anchor.y + (m[2] * dx + m[3] * dy) * zoom};
    }
    [[nodiscard]] ImVec2 centre(GridPoint p) const {
        return to_screen(static_cast<float>(p.x) + 0.5f, static_cast<float>(p.y) + 0.5f);
    }
    // A screen offset in pixels, as a grid offset.
    void to_grid(float sx, float sy, float& dx, float& dy) const {
        const float det = (m[0] * m[3] - m[1] * m[2]) * zoom;
        dx = (m[3] * sx - m[1] * sy) / det;
        dy = (m[0] * sy - m[2] * sx) / det;
    }
};

// An abyss's trail: each crack joined to its neighbours, the last ones to
// their pit. Measured: cracks sit on a ~11.5-cell lattice (16.3 diagonally), a
// pit 23-26 cells past the last crack.
void map_cracks(ImDrawList* dl, const std::vector<MapPoi>& pois, const Xform& x, float width) {
    constexpr int kCrackGap = 17;
    constexpr int kPitGap = 27;
    std::vector<const MapPoi*> nodes;
    for (const auto& poi : pois) {
        const Symbol symbol = poi_symbol(poi.kind, poi.icon);
        if (symbol == Symbol::Crack || symbol == Symbol::Pit) {
            nodes.push_back(&poi);
        }
    }
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        const bool pit_i = poi_symbol(nodes[i]->kind, nodes[i]->icon) == Symbol::Pit;
        for (std::size_t j = i + 1; j < nodes.size(); ++j) {
            const bool pit_j = poi_symbol(nodes[j]->kind, nodes[j]->icon) == Symbol::Pit;
            if (pit_i && pit_j) {
                continue;
            }
            const int gap = pit_i || pit_j ? kPitGap : kCrackGap;
            const int dx = nodes[i]->at.x - nodes[j]->at.x;
            const int dy = nodes[i]->at.y - nodes[j]->at.y;
            if (dx * dx + dy * dy > gap * gap) {
                continue;
            }
            const bool hidden = nodes[i]->hidden && nodes[j]->hidden;
            const ImU32 color = poi_color(MapPoiKind::League, "AbyssCrack");
            dl->AddLine(x.centre(nodes[i]->at), x.centre(nodes[j]->at),
                        hidden ? (color & 0x00FFFFFF) | 0x80000000 : color, width);
        }
    }
}

// Grid offsets to screen offsets for a zoom of 1, at one pixel per cell (by
// area, for the perspective).
std::array<float, 4> turn_matrix(MapTurn turn, const sim::FrameSnapshot& snap,
                                 const std::optional<sim::Sim::LiveView>& live) {
    if (turn == MapTurn::Perspective && live) {
        // How the ground about the player is drawn: ten cells along each axis.
        constexpr float kSpan = 10.0f * kCellWorld;
        const ImVec2 size = ImGui::GetIO().DisplaySize;
        const CameraSnapshot& cam = live->camera;
        ImVec2 o;
        ImVec2 ex;
        ImVec2 ey;
        if (cam.project(live->x, live->y, cam.ground_z, size.x, size.y, &o.x, &o.y) &&
            cam.project(live->x + kSpan, live->y, cam.ground_z, size.x, size.y, &ex.x, &ex.y) &&
            cam.project(live->x, live->y + kSpan, cam.ground_z, size.x, size.y, &ey.x, &ey.y)) {
            std::array<float, 4> m{ex.x - o.x, ey.x - o.x, ex.y - o.y, ey.y - o.y};
            if (const float det = std::abs(m[0] * m[3] - m[1] * m[2]); det > 1e-6f) {
                for (float& v : m) {
                    v /= std::sqrt(det);
                }
                return m;
            }
        }
    }
    const CameraSnapshot* cam = live ? &live->camera : snap.camera ? &*snap.camera : nullptr;
    if (turn != MapTurn::North && cam != nullptr) {
        // Screen-right and screen-up in grid space. Yaw 0 looks along +X+Y, a
        // quarter turn past +X.
        const float phi = cam->yaw + 0.7853981633974483f;
        return {std::sin(phi), -std::cos(phi), -std::cos(phi), -std::sin(phi)};
    }
    return {1.0f, 0.0f, 0.0f, -1.0f};
}

// Pan and zoom of one layout, kept across frames and areas.
struct MapView {
    float cx = 0.0f;
    float cy = 0.0f;
    float zoom = 0.0f;  // pixels per cell, easing towards the look's
    // While not following: the screen offset from the anchor that the wheel
    // zooms about.
    ImVec2 zoom_at{};
    bool follow = true;
    int seen_w = -1;
    int seen_h = -1;
};

// Moves the view one frame on (following, easing the zoom) and returns its
// transform.
Xform step_view(MapView& view, MapLook& look, const WalkMap& walk, ImVec2 size,
                ImVec2 anchor, ImVec2 player, const std::array<float, 4>& m) {
    if (view.seen_w != walk.width || view.seen_h != walk.height) {
        // A new area.
        view.follow = true;
        view.seen_w = walk.width;
        view.seen_h = walk.height;
    }
    const float fit = (std::min)(size.x / static_cast<float>(walk.width),
                                 size.y / static_cast<float>(walk.height));
    look.zoom = std::clamp(look.zoom, kZoomFit.min, (std::max)(kZoomFit.min, kMaxCellPx / fit));
    const float target = look.zoom * fit;
    const float old = view.zoom > 0.0f ? view.zoom : target;
    const float t = 1.0f - std::exp(-ImGui::GetIO().DeltaTime * 14.0f);
    view.zoom = std::exp(std::log(old) + (std::log(target) - std::log(old)) * t);
    if (std::abs(std::log(target / view.zoom)) < 1e-3f) {
        view.zoom = target;
    }

    Xform x{anchor, view.cx, view.cy, view.zoom, m};
    if (view.follow) {
        x.cx = view.cx = player.x;
        x.cy = view.cy = player.y;
        view.zoom_at = {};
    } else if (view.zoom != old) {
        // Keep the grid under zoom_at where it is.
        float before_x = 0.0f;
        float before_y = 0.0f;
        float after_x = 0.0f;
        float after_y = 0.0f;
        Xform before = x;
        before.zoom = old;
        before.to_grid(view.zoom_at.x, view.zoom_at.y, before_x, before_y);
        x.to_grid(view.zoom_at.x, view.zoom_at.y, after_x, after_y);
        x.cx = view.cx += before_x - after_x;
        x.cy = view.cy += before_y - after_y;
    }
    if (view.zoom == target) {
        view.zoom_at = {};
    }
    return x;
}

// The cells a door blocks while closed (its passage), as rectangles: runs of
// a row, joined with the same run of the row above. Kept per passage, which a
// door keeps until it is read anew.
const std::vector<TerrainRect>& door_cells(const Door& door) {
    struct Entry {
        std::weak_ptr<const std::vector<std::uint8_t>> passage;
        std::vector<TerrainRect> rects;
    };
    static std::unordered_map<const void*, Entry> cache;
    if (const auto it = cache.find(door.passage.get());
        it != cache.end() && it->second.passage.lock() == door.passage) {
        return it->second.rects;
    }
    if (cache.size() > 4096) {
        std::erase_if(cache, [](const auto& e) { return e.second.passage.expired(); });
    }
    std::vector<TerrainRect> rects;
    std::vector<std::size_t> above;  // rects ending at the row above
    std::vector<std::size_t> row;
    for (int y = door.y0; y < door.y1; ++y) {
        row.clear();
        for (int x = door.x0; x < door.x1;) {
            if (door.nibble(x, y) == 0) {
                ++x;
                continue;
            }
            const int first = x;
            while (x < door.x1 && door.nibble(x, y) != 0) {
                ++x;
            }
            const auto same = std::find_if(above.begin(), above.end(), [&](std::size_t i) {
                return rects[i].x == first && rects[i].w == x - first;
            });
            if (same != above.end()) {
                ++rects[*same].h;
                row.push_back(*same);
            } else {
                row.push_back(rects.size());
                rects.push_back({first, y, x - first, 1, 0});
            }
        }
        std::swap(above, row);
    }
    auto& entry = cache[door.passage.get()];
    entry = {door.passage, std::move(rects)};
    return entry.rects;
}

// ---- Drawing --------------------------------------------------------------

// The map in the clip rectangle: terrain, coverage, the tour, auto-play,
// monsters and POIs.
void draw_body(ImDrawList* dl, const sim::FrameSnapshot& snap, const MapOptions& opts,
               const MapLook& look, Terrain& terrain, const Xform& x, ImVec2 clip_min,
               ImVec2 clip_max, ImVec2 player, bool cell_grid) {
    const auto& activity = snap.activity;
    const auto& explore = snap.explore;
    const auto& pilot = snap.pilot;
    const float zoom = x.zoom;

    dl->PushClipRect(clip_min, clip_max, true);
    if (look.backdrop > 0.0f) {
        dl->AddRectFilled(clip_min, clip_max, IM_COL32(12, 12, 14, static_cast<int>(look.backdrop * 255.0f)));
    }

    // The grid rectangle in view, for culling.
    float min_gx = x.cx;
    float max_gx = x.cx;
    float min_gy = x.cy;
    float max_gy = x.cy;
    for (const float sx : {clip_min.x, clip_max.x}) {
        for (const float sy : {clip_min.y, clip_max.y}) {
            float dx = 0.0f;
            float dy = 0.0f;
            x.to_grid(sx - x.anchor.x, sy - x.anchor.y, dx, dy);
            min_gx = (std::min)(min_gx, x.cx + dx);
            max_gx = (std::max)(max_gx, x.cx + dx);
            min_gy = (std::min)(min_gy, x.cy + dy);
            max_gy = (std::max)(max_gy, x.cy + dy);
        }
    }
    const int x_first = static_cast<int>(std::floor(min_gx)) - 1;
    const int x_last = static_cast<int>(std::ceil(max_gx)) + 1;
    const int y_first = static_cast<int>(std::floor(min_gy)) - 1;
    const int y_last = static_cast<int>(std::ceil(max_gy)) + 1;
    const auto quad = [&](float x0, float y0, float x1, float y1, ImU32 color) {
        dl->AddQuadFilled(x.to_screen(x0, y1), x.to_screen(x1, y1), x.to_screen(x1, y0),
                          x.to_screen(x0, y0), color);
    };

    if (look.fill > 0.0f) {
        const int alpha = static_cast<int>(look.fill * 255.0f);
        for (const TerrainRect& r : terrain.fill_at(fill_level(zoom))) {
            if (r.x + r.w < x_first || r.x > x_last || r.y + r.h < y_first || r.y > y_last) {
                continue;
            }
            const int g = (std::min)(42 + static_cast<int>(r.n) * 8, 160);
            quad(static_cast<float>(r.x), static_cast<float>(r.y),
                 static_cast<float>(r.x + r.w), static_cast<float>(r.y + r.h),
                 IM_COL32(28, g, 36, alpha));
        }
    }

    if (opts.coverage && explore.cover_w > 0) {
        // Tints the walkable ground only: each terrain rectangle split at the
        // cover cells it spans, coloured by their state (and owner while
        // showing areas).
        constexpr int kCell = sim::kCoverBlock;
        const auto key_of = [&](int cx, int cy) -> std::uint32_t {
            const auto i = static_cast<std::size_t>(cy * explore.cover_w + cx);
            return (opts.areas ? std::uint32_t{explore.owner[i]} : 0u) << 8 |
                   explore.cover[i];
        };
        const auto color_of = [&](std::uint32_t key) -> ImU32 {
            const auto state = static_cast<sim::CoverState>(key & 0xFF);
            if (const std::uint32_t owner = key >> 8;
                owner != 0 && state != sim::CoverState::None) {
                // Golden-ratio hues keep neighbouring stops apart. Seen cells
                // are fainter than ones still to visit.
                float r = 0.0f;
                float g = 0.0f;
                float b = 0.0f;
                ImGui::ColorConvertHSVtoRGB(
                    std::fmod(static_cast<float>(owner) * 0.618034f, 1.0f), 0.65f,
                    1.0f, r, g, b);
                const int a = state == sim::CoverState::Open ? 70 : 35;
                return IM_COL32(static_cast<int>(r * 255), static_cast<int>(g * 255),
                                static_cast<int>(b * 255), a);
            }
            switch (state) {
                case sim::CoverState::Open:
                    return IM_COL32(230, 140, 50, 55);
                case sim::CoverState::Covered:
                    return IM_COL32(120, 160, 210, 22);
                case sim::CoverState::Skipped:
                    return IM_COL32(220, 50, 50, 66);
                default:
                    return 0;
            }
        };
        for (const TerrainRect& r : terrain.fill_at(fill_level(zoom))) {
            if (r.x + r.w < x_first || r.x > x_last || r.y + r.h < y_first || r.y > y_last) {
                continue;
            }
            const int cx0 = (std::max)(0, r.x / kCell);
            const int cx1 = (std::min)(explore.cover_w - 1, (r.x + r.w - 1) / kCell);
            const int cy0 = (std::max)(0, r.y / kCell);
            const int cy1 = (std::min)(explore.cover_h - 1, (r.y + r.h - 1) / kCell);
            for (int cy = cy0; cy <= cy1; ++cy) {
                for (int cx = cx0; cx <= cx1; ++cx) {
                    if (const ImU32 color = color_of(key_of(cx, cy)); color != 0) {
                        quad(static_cast<float>((std::max)(r.x, cx * kCell)),
                             static_cast<float>((std::max)(r.y, cy * kCell)),
                             static_cast<float>((std::min)(r.x + r.w, (cx + 1) * kCell)),
                             static_cast<float>((std::min)(r.y + r.h, (cy + 1) * kCell)),
                             color);
                    }
                }
            }
        }
    }

    if (look.outline > 0.0f) {
        const ImU32 color = with_alpha(opts.outline_rgb, look.outline);
        std::vector<ImVec2> line;
        for (const Contour& c : terrain.wall_loops()) {
            // Out of view, or too small to see.
            if (c.x1 < static_cast<float>(x_first) || c.x0 > static_cast<float>(x_last) ||
                c.y1 < static_cast<float>(y_first) || c.y0 > static_cast<float>(y_last) ||
                (std::max)(c.x1 - c.x0, c.y1 - c.y0) * zoom < 2.0f) {
                continue;
            }
            line.clear();
            for (const ImVec2& p : c.pts) {
                line.push_back(x.to_screen(p.x, p.y));
            }
            dl->AddPolyline(line.data(), static_cast<int>(line.size()), color,
                            ImDrawFlags_Closed, opts.outline_width);
        }
    }

    const float s = opts.marks;
    if (opts.route) {
        // The tour in its walking order: pending stops numbered and joined
        // from the end of the current leg; finished ones dim (reached green,
        // seen on the way grey, given up red).
        const float r = (std::max)(zoom * 3.0f, 3.0f) * s;
        std::vector<ImVec2> order;
        int last_number = -1;
        if (!explore.path.empty()) {
            order.push_back(x.centre(explore.path.back()));
        }
        for (const auto& stop : explore.stops) {
            const ImVec2 at = x.centre(stop.at);
            switch (stop.state) {
                case sim::StopState::Pending: {
                    const bool current = stop.number == explore.stop_current;
                    if (!current || order.empty()) {
                        // The planned walk from the stop before, when that is
                        // still ahead; straight from wherever else.
                        if (!order.empty() && stop.number == last_number + 1) {
                            for (const auto& p : stop.link) {
                                order.push_back(x.centre(p));
                            }
                        }
                        order.push_back(at);
                    }
                    last_number = stop.number;
                    const ImU32 col = current ? IM_COL32(255, 235, 120, 255)
                                              : IM_COL32(255, 210, 70, 170);
                    dl->AddCircle(at, r, col, 12, current ? 2.0f : 1.0f);
                    char label[16];
                    std::snprintf(label, sizeof(label), "%d", stop.number);
                    dl->AddText(ImVec2(at.x + r + 2.0f, at.y - r - 2.0f),
                                current ? IM_COL32(255, 245, 170, 255)
                                        : IM_COL32(255, 210, 70, 200),
                                label);
                    break;
                }
                case sim::StopState::Reached:
                    dl->AddCircleFilled(at, r * 0.5f, IM_COL32(120, 220, 120, 120));
                    break;
                case sim::StopState::Passed:
                    dl->AddCircleFilled(at, r * 0.5f, IM_COL32(150, 150, 150, 110));
                    break;
                case sim::StopState::Skipped:
                    dl->AddCircleFilled(at, r * 0.5f, IM_COL32(230, 60, 60, 170));
                    break;
            }
        }
        if (order.size() >= 2) {
            dl->AddPolyline(order.data(), static_cast<int>(order.size()),
                            IM_COL32(255, 210, 70, 70), ImDrawFlags_None, 1.0f);
        }
        if (explore.path.size() >= 2) {
            std::vector<ImVec2> line;
            line.reserve(explore.path.size());
            for (const auto& p : explore.path) {
                line.push_back(x.centre(p));
            }
            dl->AddPolyline(line.data(), static_cast<int>(line.size()),
                            IM_COL32(255, 210, 70, 230), ImDrawFlags_None, 2.0f);
        }
        if (explore.destination) {
            // Where auto-play is going instead of exploring.
            const ImVec2 at = x.centre(*explore.destination);
            const float d = (std::max)(zoom * 4.0f, 6.0f) * s;
            const ImU32 color = IM_COL32(255, 120, 230, 255);
            dl->AddLine(ImVec2(at.x - d, at.y - d), ImVec2(at.x + d, at.y + d), color, 2.0f);
            dl->AddLine(ImVec2(at.x - d, at.y + d), ImVec2(at.x + d, at.y - d), color, 2.0f);
        }
    }

    const ImVec2 me = x.to_screen(player.x, player.y);
    if (cell_grid && activity.valid && zoom >= 4.0f) {
        // Location cells about the player, when they are big enough to see.
        const float x0 = static_cast<float>(activity.pos.x - kCellGridHalf);
        const float y0 = static_cast<float>(activity.pos.y - kCellGridHalf);
        const float n = static_cast<float>(2 * kCellGridHalf + 1);
        const ImU32 color = IM_COL32(255, 255, 255, 110);
        for (int i = 0; i <= 2 * kCellGridHalf + 1; ++i) {
            const float f = static_cast<float>(i);
            dl->AddLine(x.to_screen(x0 + f, y0), x.to_screen(x0 + f, y0 + n), color);
            dl->AddLine(x.to_screen(x0, y0 + f), x.to_screen(x0 + n, y0 + f), color);
        }
        const float px = static_cast<float>(activity.pos.x);
        const float py = static_cast<float>(activity.pos.y);
        quad(px, py, px + 1.0f, py + 1.0f, IM_COL32(255, 255, 255, 60));
    }
    if (activity.valid && opts.ranges) {
        // What the client knows of (and exploring counts as seen), and where
        // its entities are awake. Squares about the player, in cells.
        const auto square = [&](int half, ImU32 color) {
            const auto h = static_cast<float>(half);
            dl->AddQuad(x.to_screen(player.x - h, player.y - h),
                        x.to_screen(player.x + h, player.y - h),
                        x.to_screen(player.x + h, player.y + h),
                        x.to_screen(player.x - h, player.y + h), color, 1.0f);
        };
        square(kKnownRange, IM_COL32(70, 130, 210, 110));
        square(kAwakeRange, IM_COL32(110, 150, 240, 60));
    }
    if (opts.autoplay) {
        if (activity.valid && pilot.has_aim) {
            const ImU32 color = aim_color(pilot.mode);
            dl->AddLine(me, x.centre(pilot.aim), color, 2.0f);
            dl->AddCircle(x.centre(pilot.aim), (std::max)(zoom * 1.2f, 4.0f) * s, color, 16,
                          1.5f);
        }
        if (activity.valid && explore.running && pilot.range > 0.0f) {
            // Attack range, green when an attack could go out.
            dl->AddCircle(me, pilot.range * zoom,
                          pilot.attack_ready ? IM_COL32(120, 220, 120, 90)
                                             : IM_COL32(220, 120, 120, 70),
                          48, 1.0f);
        }
        for (const auto& t : pilot.tracks) {
            if (t.policy != sim::TargetPolicy::Ignore) {
                dl->AddCircle(x.centre(t.at), (std::max)(zoom * 1.6f, 5.0f) * s,
                              track_color(t, 200), 12, 1.0f);
            }
        }
        if (pilot.focus) {
            if (activity.valid) {
                dl->AddLine(me, x.centre(pilot.focus->at), IM_COL32(240, 60, 60, 120), 1.0f);
            }
            dl->AddCircle(x.centre(pilot.focus->at), (std::max)(zoom * 2.5f, 7.0f) * s,
                          IM_COL32(240, 60, 60, 255), 20, 2.0f);
        }
        // What else is on offer (loot, chests): a diamond, filled for the chosen.
        const auto& decision = pilot.decision;
        for (std::size_t i = 0; i < decision.tasks.size(); ++i) {
            const auto& t = decision.tasks[i];
            if (t.key.kind != sim::TaskKind::Loot && t.key.kind != sim::TaskKind::Activate &&
                t.key.kind != sim::TaskKind::Guard) {
                continue;
            }
            const ImVec2 c = x.centre(t.at);
            const float r = (std::max)(zoom * 1.8f, 5.0f) * s;
            const ImU32 color = t.why_not != nullptr ? IM_COL32(150, 150, 150, 140)
                                                     : IM_COL32(120, 220, 255, 220);
            if (static_cast<int>(i) == decision.chosen) {
                dl->AddQuadFilled(ImVec2(c.x, c.y - r), ImVec2(c.x + r, c.y),
                                  ImVec2(c.x, c.y + r), ImVec2(c.x - r, c.y), color);
            } else {
                dl->AddQuad(ImVec2(c.x, c.y - r), ImVec2(c.x + r, c.y), ImVec2(c.x, c.y + r),
                            ImVec2(c.x - r, c.y), color, 1.5f);
            }
        }
    }

    const float mark = (std::max)(zoom * 0.65f, 2.0f) * s;
    if (opts.monsters) {
        for (const auto& m : activity.monsters) {
            // Asleep: as last seen, about once a second.
            if (m.asleep) {
                dl->AddCircle(x.centre(m.at), mark, rarity_color(m.rarity), 8, 1.0f);
            } else {
                dl->AddCircleFilled(x.centre(m.at), mark, rarity_color(m.rarity));
            }
        }
    }
    if (opts.pois) {
        // Doors (and a breach's walls): the walk grid has them all open, so
        // the route goes through. A closed one tints the cells it blocks.
        for (const auto& door : activity.doors) {
            if (!door.closed || door.x1 < x_first || door.x0 > x_last || door.y1 < y_first ||
                door.y0 > y_last) {
                continue;
            }
            for (const TerrainRect& r : door_cells(door)) {
                quad(static_cast<float>(r.x), static_cast<float>(r.y),
                     static_cast<float>(r.x + r.w), static_cast<float>(r.y + r.h),
                     IM_COL32(230, 150, 60, 90));
            }
        }
        map_cracks(dl, activity.pois, x, (std::max)(zoom * 0.4f, 1.5f) * s);
        for (const auto& poi : activity.pois) {
            const float r = (std::max)(mark, 2.5f);
            const ImVec2 p = x.centre(poi.at);
            // An opened chest or finished essence is spent; a hidden one is
            // known but not there yet: a faint ring.
            const bool spent = activatable(poi.kind) && (poi.opened || !poi.targetable);
            const ImU32 full = poi_color(poi.kind, poi.icon);
            const ImU32 color = poi.hidden ? (full & 0x00FFFFFF) | 0x80000000 : full;
            if (const Symbol symbol = poi_symbol(poi.kind, poi.icon); symbol != Symbol::Dot) {
                // A monster the game shows is drawn with the monsters.
                if (symbol != Symbol::Monster || poi.hidden) {
                    draw_symbol(dl, symbol, p, r, color, poi.hidden);
                }
                continue;
            }
            if (poi.hidden) {
                dl->AddCircle(p, r, color, 16, 1.5f);
            } else {
                dl->AddCircleFilled(p, r, spent ? IM_COL32(110, 110, 110, 160) : color);
            }
            if (opts.labels && poi.kind != MapPoiKind::Chest && !spent) {
                const char* name = poi_label(poi);
                const ImVec2 at(p.x + r + 3.0f, p.y - ImGui::GetTextLineHeight() * 0.5f);
                dl->AddText(ImVec2(at.x + 1.0f, at.y + 1.0f), IM_COL32(0, 0, 0, 200), name);
                dl->AddText(at, color, name);
            }
        }
    }
    if (activity.valid) {
        const float r = (std::max)(zoom * 0.9f, 3.5f) * s;
        dl->AddCircleFilled(me, r + 1.5f, IM_COL32(0, 0, 0, 200));
        dl->AddCircleFilled(me, r, IM_COL32(120, 200, 230, 255));
    }
    dl->PopClipRect();
}

// The POI nearest the mouse, within 14 pixels.
const MapPoi* poi_under_mouse(const sim::FrameSnapshot& snap, const Xform& x) {
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    const MapPoi* best = nullptr;
    float best_d = 14.0f * 14.0f;
    for (const auto& poi : snap.activity.pois) {
        const ImVec2 p = x.centre(poi.at);
        const float d = (p.x - mouse.x) * (p.x - mouse.x) + (p.y - mouse.y) * (p.y - mouse.y);
        if (d < best_d) {
            best_d = d;
            best = &poi;
        }
    }
    return best;
}

// The player in grid coordinates: as of now when the live view is read, else
// the centre of the snapshot's cell.
ImVec2 player_at(const sim::FrameSnapshot& snap, const std::optional<sim::Sim::LiveView>& live) {
    if (live) {
        return {live->x / kCellWorld, live->y / kCellWorld};
    }
    return {static_cast<float>(snap.activity.pos.x) + 0.5f,
            static_cast<float>(snap.activity.pos.y) + 0.5f};
}

// Each layout's pan and zoom.
MapView g_views[kMapLayouts];

// One window either way, click-through unless Ctrl is held: a window to place
// and size, or the whole screen about the player behind every other window.
// With Ctrl: drag to pan, wheel to zoom, double-click to follow the player
// again, Shift+click to go there; right-drag moves the window.
void draw_map_window(const sim::FrameSnapshot& snap, sim::Sim& sim, MapOptions& opts,
                     bool cell_grid, const std::optional<sim::Sim::LiveView>& live) {
    const bool overlay = opts.layout == MapLayout::Overlay;
    MapView& view = g_views[static_cast<int>(opts.layout)];
    const bool ctrl = ImGui::GetIO().KeyCtrl;
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoFocusOnAppearing |
        ImGuiWindowFlags_NoNav;
    if (!ctrl) {
        flags |= ImGuiWindowFlags_NoInputs;
    }
    if (overlay) {
        flags |= ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus;
        ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
        ImGui::SetNextWindowSize(display);
    } else {
        ImGui::SetNextWindowSize(ImVec2(300.0f, 300.0f), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowPos(ImVec2((std::max)(display.x - 320.0f, 20.0f), 20.0f),
                                ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSizeConstraints(
            ImVec2(160.0f, 160.0f),
            ImVec2((std::max)(display.x, 160.0f), (std::max)(display.y, 160.0f)));
    }
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize,
                        !overlay && opts.border ? 1.0f : 0.0f);
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.62f, 0.70f, 0.62f, 0.6f));
    const bool open = ImGui::Begin(overlay ? kMapOverlayWindow : kMapWindow, nullptr, flags);
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
    if (overlay) {
        // Under every other window, for input as for drawing.
        ImGui::BringWindowToDisplayBack(ImGui::GetCurrentWindow());
    }
    if (!open) {
        ImGui::End();
        return;
    }

    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const ImVec2 size((std::max)(avail.x, 32.0f), (std::max)(avail.y, 32.0f));
    const ImVec2 end(origin.x + size.x, origin.y + size.y);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImGui::InvisibleButton("##mapview", size,
                           ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    const bool hovered = ImGui::IsItemHovered();
    const bool active = ImGui::IsItemActive();
    const Status status = status_of(snap.explore, snap.pilot);
    const float status_h = ImGui::GetTextLineHeight() + 4.0f;
    // The window's status line runs along its bottom; the overlay's sits at the
    // top of the screen, as wide as its text.
    ImVec2 status_min(origin.x, end.y - status_h);
    ImVec2 status_max = end;
    if (overlay) {
        const float w =
            ImGui::CalcTextSize(status.state).x + ImGui::CalcTextSize(status.progress).x + 36.0f;
        status_min = ImVec2((size.x - w) * 0.5f, 4.0f);
        status_max = ImVec2(status_min.x + w, status_min.y + status_h);
    }

    const auto& walk = snap.activity.walk;
    if (walk && walk->width > 0 && walk->height > 0) {
        MapLook& look = opts.look();
        const ImVec2 player = player_at(snap, live);
        // The overlay puts the map's player where the game draws the player.
        ImVec2 anchor(origin.x + size.x * 0.5f, origin.y + size.y * 0.5f);
        if (overlay && live) {
            const CameraSnapshot& cam = live->camera;
            ImVec2 p;
            if (cam.project(live->x, live->y, cam.ground_z, display.x, display.y, &p.x, &p.y)) {
                anchor = p;
            }
        }
        const auto m = turn_matrix(look.turn, snap, live);
        if (hovered && ImGui::GetIO().MouseWheel != 0.0f) {
            // Following zooms about the player; otherwise about the mouse.
            look.zoom *= ImGui::GetIO().MouseWheel < 0.0f ? 1.0f / 1.25f : 1.25f;
            view.zoom_at = ImVec2(ImGui::GetIO().MousePos.x - anchor.x,
                                  ImGui::GetIO().MousePos.y - anchor.y);
            mark_settings_dirty();
        }
        if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            view.follow = true;
        }
        if (active && ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
            const Xform at{anchor, view.cx, view.cy, view.zoom > 0.0f ? view.zoom : 1.0f, m};
            float dx = 0.0f;
            float dy = 0.0f;
            at.to_grid(ImGui::GetIO().MouseDelta.x, ImGui::GetIO().MouseDelta.y, dx, dy);
            view.cx -= dx;
            view.cy -= dy;
            view.follow = false;
        }
        const Xform x = step_view(view, look, *walk, size, anchor, player, m);
        if (hovered && ImGui::GetIO().KeyShift && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            const ImVec2 mouse = ImGui::GetIO().MousePos;
            float dx = 0.0f;
            float dy = 0.0f;
            x.to_grid(mouse.x - anchor.x, mouse.y - anchor.y, dx, dy);
            sim.go_to({static_cast<int>(std::floor(x.cx + dx)),
                       static_cast<int>(std::floor(x.cy + dy))});
        }
        draw_body(dl, snap, opts, look, terrain_of(walk), x, origin, end, player, cell_grid);
        if (hovered) {
            if (const MapPoi* poi = poi_under_mouse(snap, x); poi != nullptr) {
                ImGui::SetTooltip("%s%s", poi_label(*poi),
                                  poi->hidden ? " (not shown by the game yet)" : "");
            }
        }
    } else if (!overlay) {
        dl->AddRectFilled(origin, end, IM_COL32(12, 12, 14, 160));
        dl->AddText(ImVec2(origin.x + 8.0f, origin.y + 28.0f), IM_COL32(220, 220, 220, 230),
                    "walk grid unreadable");
    }
    if (!overlay && active && ImGui::IsMouseDragging(ImGuiMouseButton_Right)) {
        ImVec2 pos = ImGui::GetWindowPos();
        pos.x += ImGui::GetIO().MouseDelta.x;
        pos.y += ImGui::GetIO().MouseDelta.y;
        ImGui::SetWindowPos(pos);
    }

    if (opts.status) {
        draw_status(dl, status, status_min, status_max);
    }
    if (ctrl && hovered) {
        const char* hint = overlay ? "drag pan    wheel zoom    double-click follow    shift-click go"
                                   : "drag pan    right-drag move    wheel zoom    "
                                     "double-click follow    shift-click go";
        const ImVec2 text(origin.x + 8.0f, overlay ? status_max.y + 6.0f : origin.y + 6.0f);
        const ImVec2 ts = ImGui::CalcTextSize(hint);
        dl->AddRectFilled(ImVec2(text.x - 4.0f, text.y - 1.0f),
                          ImVec2(text.x + ts.x + 4.0f, text.y + ts.y + 1.0f),
                          IM_COL32(8, 8, 10, 170));
        dl->AddText(text, IM_COL32(235, 235, 235, 230), hint);
    }
    ImGui::End();
}

}  // namespace

bool map_tab(const sim::FrameSnapshot& snap, View& view) {
    MapOptions& o = view.map_opts;
    bool changed = ImGui::Checkbox("show (F11)", &view.map);
    ImGui::SameLine();
    int layout = static_cast<int>(o.layout);
    changed |= ImGui::RadioButton("window", &layout, static_cast<int>(MapLayout::Window));
    tooltip("A window to place: hold Ctrl to pan, zoom, move it, and Ctrl+Shift+click "
            "to send auto-play there.");
    ImGui::SameLine();
    changed |= ImGui::RadioButton("overlay", &layout, static_cast<int>(MapLayout::Overlay));
    tooltip("The whole screen about the player, under the other windows and "
            "click-through unless Ctrl is held, like the game's own map. Shift+F11 "
            "switches.");
    o.layout = static_cast<MapLayout>(layout);

    const auto* walk = snap.activity.walk.get();
    MapView& nav = g_views[layout];
    if (ImGui::Button("fit the area") && walk != nullptr) {
        nav.follow = false;
        nav.zoom_at = {};
        o.look().zoom = 1.0f;
        nav.cx = static_cast<float>(walk->width) * 0.5f;
        nav.cy = static_cast<float>(walk->height) * 0.5f;
        changed = true;
    }
    ImGui::SameLine();
    ImGui::Checkbox("follow the player", &nav.follow);
    tooltip("Panning stops following; Ctrl+double-click on the map follows again.");

    ImGui::PushItemWidth(ImGui::GetFontSize() * 12.0f);
    MapLook& look = o.look();
    ImGui::SeparatorText(o.layout == MapLayout::Window ? "As the window" : "As the overlay");
    int turn = static_cast<int>(look.turn);
    if (ImGui::Combo("up", &turn, "north\0turns with the camera\0as the game draws it\0")) {
        look.turn = static_cast<MapTurn>(turn);
        changed = true;
    }
    tooltip("north: the grid fixed. turns with the camera: rotated so up is the "
            "camera's up. as the game draws it: the camera's perspective of the "
            "ground, so the overlay lines up with the game.");
    changed |= ImGui::SliderFloat("zoom", &look.zoom, kZoomFit.min, kZoomFit.max,
                                  "%.2f× the whole area", ImGuiSliderFlags_Logarithmic);
    changed |= percent_slider("backdrop", &look.backdrop, {0.0f, 1.0f}, "%.0f%%");
    tooltip("The dark ground behind the map. 0 leaves it out.");
    changed |= percent_slider("terrain fill", &look.fill, {0.0f, 1.0f}, "%.0f%%");
    tooltip("Walkable ground, brighter further from walls. 0 leaves it out.");
    changed |= percent_slider("walls", &look.outline, {0.0f, 1.0f}, "%.0f%%");
    tooltip("The outline of walkable ground. 0 leaves it out.");

    ImGui::SeparatorText("Both layouts");
    float rgb[3] = {static_cast<float>((o.outline_rgb >> 16) & 0xFF) / 255.0f,
                    static_cast<float>((o.outline_rgb >> 8) & 0xFF) / 255.0f,
                    static_cast<float>(o.outline_rgb & 0xFF) / 255.0f};
    if (ImGui::ColorEdit3("wall colour", rgb, ImGuiColorEditFlags_NoInputs)) {
        o.outline_rgb = static_cast<int>(rgb[0] * 255.0f + 0.5f) << 16 |
                        static_cast<int>(rgb[1] * 255.0f + 0.5f) << 8 |
                        static_cast<int>(rgb[2] * 255.0f + 0.5f);
        changed = true;
    }
    changed |= ImGui::SliderFloat("wall width", &o.outline_width, 1.0f, 4.0f, "%.1f px");
    changed |= ImGui::SliderFloat("mark size", &o.marks, 0.5f, 3.0f, "%.1f×");
    ImGui::PopItemWidth();

    const auto box = [&](const char* label, bool* v, const char* tip, bool same_line) {
        if (same_line) {
            ImGui::SameLine(ImGui::GetFontSize() * 9.0f);
        }
        changed |= ImGui::Checkbox(label, v);
        if (*tip != '\0') {
            tooltip(tip);
        }
    };
    box("monsters", &o.monsters, "Filled awake, hollow asleep (as last seen).", false);
    box("POIs", &o.pois,
        "Everything the game's minimap has an icon for (exits, portals, waypoints, "
        "NPCs, quest objects, lore, league mechanics, ...), chests, bosses, closed doors "
        "and walls (the cells they block). "
        "A faint ring: the game knows of it but does not show it yet.",
        true);
    box("POI names", &o.labels,
        "Beside every POI that is neither a plain chest nor has a symbol of its own "
        "(exits, waypoints, bosses, augury encounters, breaches, blight pumps, league "
        "monsters); league mechanics by their minimap icon.",
        false);
    box("route", &o.route, "Auto-play's tour, the path ahead, and where it is sent.", true);
    box("auto-play", &o.autoplay,
        "Where it aims, its focus, tracked monsters, loot and chests on offer, "
        "attack range.",
        false);
    box("coverage", &o.coverage, "What auto-play has seen (blue) and has still to see (orange).",
        true);
    box("stop areas", &o.areas, "Coverage tinted by the stop that sees each cell.", false);
    box("ranges", &o.ranges, "How far the client knows of and wakes entities.", true);
    box("status line", &o.status, "Auto-play's state and progress.", false);
    box("window frame", &o.border, "", true);

    if (walk != nullptr) {
        ImGui::TextDisabled("%d×%d tiles · %zu pois · %zu monsters", walk->tile_cols,
                            walk->tile_rows, snap.activity.pois.size(),
                            snap.activity.monsters.size());
    }
    // Every kind, then the league icons with a symbol of their own.
    const auto legend = [](std::size_t i, MapPoiKind kind, std::string_view icon,
                           const char* name) {
        if (i % 6 != 0) {
            ImGui::SameLine();
        }
        const ImU32 color = poi_color(kind, icon);
        if (const Symbol symbol = poi_symbol(kind, icon); symbol != Symbol::Dot) {
            const float h = ImGui::GetTextLineHeight();
            const ImVec2 at = ImGui::GetCursorScreenPos();
            draw_symbol(ImGui::GetWindowDrawList(), symbol,
                        ImVec2(at.x + h * 0.5f, at.y + h * 0.55f), h * 0.13f, color, false);
            ImGui::Dummy(ImVec2(h, h));
            ImGui::SameLine(0.0f, 2.0f);
        }
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(color), "%s", name);
    };
    for (std::size_t i = 0; i < kMapPoiKinds; ++i) {
        const auto kind = static_cast<MapPoiKind>(i);
        legend(i, kind, "", poi_name(kind));
    }
    legend(kMapPoiKinds, MapPoiKind::League, "AuguryEncounter", "augury");
    legend(kMapPoiKinds + 1, MapPoiKind::League, "Breach", "breach");
    legend(kMapPoiKinds + 2, MapPoiKind::League, "BlightCore", "blight pump");
    legend(kMapPoiKinds + 3, MapPoiKind::League, "AbyssPit", "abyss");
    ImGui::TextDisabled("F11 map · Shift+F11 layout · Ctrl on the map to pan and zoom");
    return changed;
}

void draw_map(const sim::FrameSnapshot& snap, sim::Sim& sim, View& view,
              const std::optional<sim::Sim::LiveView>& live) {
    // Out of the way of the game's menus, and so not taking their clicks.
    if (snap.game_ui && snap.game_ui->menu_open()) {
        return;
    }
    draw_map_window(snap, sim, view.map_opts, view.cell_grid, live);
}

}  // namespace poe::ui
