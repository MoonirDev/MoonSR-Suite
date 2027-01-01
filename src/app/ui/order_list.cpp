// TextBlock and OrderList (see controls.h). Threading: UI thread only.
#include "controls.h"
#include "view.h"

#include <algorithm>
#include <cmath>

namespace moonsr::app::ui {

namespace {
constexpr float kPadL = 16.0f;
constexpr float kBtn = 32.0f;
constexpr float kBtnRight = 16.0f;
constexpr float kPillH = 22.0f;
constexpr float kControlY = 33.0f;

// A short sample of the stream, not a capture or a claimed interpolation ratio.
void DrawFrames(Canvas& c, const Palette& p, float x, float y, bool generated, bool scaled) {
    const float w = scaled ? 32.0f : 24.0f, h = w * 0.58f;
    c.Line(x, y, x + 152.0f, y, p.divider);
    for (int i = 0; i < 5; ++i) {
        const bool synthetic = i % 2 != 0;
        if (synthetic && !generated) continue;
        const float cx = x + 38.0f * i;
        const Rect r{cx - w / 2, y - h / 2, cx + w / 2, y + h / 2};
        const auto ink = synthetic ? p.success.icon : p.accent;
        c.FillRound(r, 2, Mix(p.popupFill, ink, 0.12f));
        if (synthetic) c.DashedRect(r, ink);
        else c.StrokeRound(r, 2, ink);
        c.FillCircle(cx + (i - 2) * w * 0.14f, y - h * 0.20f, 1.8f, ink);
        c.Line(r.left + 2, r.bottom - 2, cx - 3, y, ink);
        c.Line(cx - 3, y, cx + 1, y + 3, ink);
        c.Line(cx + 1, y + 3, cx + 5, y + 1, ink);
        c.Line(cx + 5, y + 1, r.right - 2, r.bottom - 2, ink);
    }
}
}  // namespace

// ---------------------------------------------------------------------------------------------------------------------
// TextBlock
// ---------------------------------------------------------------------------------------------------------------------

void TextBlock::SetText(const std::wstring& t) {
    if (text == t) return;
    text = t;
    if (view) view->RequestLayout();
    Invalidate();
}

float TextBlock::HeightForWidth(const Gfx& g, float width) const {
    const float th = g.MeasureHeight(text, Font::Body, width - 32.0f);
    return 16.0f + (title.empty() ? 0.0f : 28.0f) + th + 16.0f;
}

void TextBlock::Draw(Canvas& c, const Palette& p) {
    c.FillRound(bounds, metric::kCardRadius, p.cardFill);
    c.StrokeRound(bounds, metric::kCardRadius, p.cardStroke);
    float top = bounds.top + 16.0f;
    if (!title.empty()) {
        c.Text(title, Rect{bounds.left + 16.0f, top - 4.0f, bounds.right - 16.0f, top + 22.0f}, Font::BodyStrong, p.text);
        top += 28.0f;
    }
    c.Text(text, Rect{bounds.left + 16.0f, top, bounds.right - 16.0f, bounds.bottom - 8.0f}, Font::Body, p.text,
           HAlign::Left, true);
}

// ---------------------------------------------------------------------------------------------------------------------
// OrderList
// ---------------------------------------------------------------------------------------------------------------------

void OrderList::SetBadge(int id, const std::wstring& badge, bool on, const std::wstring& note) {
    for (Entry& e : entries) {
        if (e.id != id) continue;
        if (e.badge == badge && e.badgeOn == on && e.note == note) return;
        e.badge = badge;
        e.badgeOn = on;
        e.note = note;
        Invalidate();
        return;
    }
}

bool OrderList::MoveEntry(int from, int to) {
    const int n = static_cast<int>(entries.size());
    if (from < 0 || from >= n || to < 0 || to >= n || from == to) return false;
    std::vector<std::pair<int, float>> oldPositions;
    for (size_t i = 0; i < entries.size(); ++i) oldPositions.emplace_back(entries[i].id, RowTop(i));
    Entry moved = entries[static_cast<size_t>(from)];
    entries.erase(entries.begin() + from);
    entries.insert(entries.begin() + to, moved);
    anim_.clear();
    for (int i = 0; i < n; ++i) {
        const int id = entries[static_cast<size_t>(i)].id;
        for (const auto& [oldId, top] : oldPositions)
            if (oldId == id && top != RowTop(i)) anim_.emplace_back(id, top - RowTop(i));
    }
    sel_ = to;
    if (view) view->RequestAnimation();
    Invalidate();
    if (onChange) onChange();
    return true;
}

bool OrderList::Tick(float dt) {
    if (anim_.empty()) return false;
    const float step = dt / 0.14f * kRowH;
    for (auto& a : anim_) {
        if (std::fabs(a.second) <= step) a.second = 0.0f;
        else a.second -= std::copysign(step, a.second);
    }
    anim_.erase(std::remove_if(anim_.begin(), anim_.end(), [](const auto& a) { return a.second == 0.0f; }), anim_.end());
    return !anim_.empty();
}

float OrderList::RowStart(size_t index) const {
    float y = 0;
    for (size_t i = 0; i < index; ++i) {
        y += kRowH;
        if (!entries[i].upload.empty()) y += kCopyH;
        if (!entries[i].download.empty()) y += kCopyH;
    }
    return y;
}

float OrderList::RowTop(size_t index) const {
    return bounds.top + RowStart(index) + (entries[index].upload.empty() ? 0 : kCopyH);
}

int OrderList::RowAt(float y) const {
    if (y < 0) return -1;
    for (size_t i = 0; i < entries.size(); ++i)
        if (y < RowStart(i + 1)) return static_cast<int>(i);
    return static_cast<int>(entries.size());
}

Rect OrderList::UpRect(int row) const {
    const float cy = RowTop(row) + kControlY;
    const float r = bounds.right - kBtnRight - kBtn - 8.0f;
    return Rect{r - kBtn, cy - kBtn * 0.5f, r, cy + kBtn * 0.5f};
}

Rect OrderList::DownRect(int row) const {
    const float cy = RowTop(row) + kControlY;
    return Rect{bounds.right - kBtnRight - kBtn, cy - kBtn * 0.5f, bounds.right - kBtnRight, cy + kBtn * 0.5f};
}

OrderList::Hit OrderList::HitAt(float x, float y, int* row) const {
    // x, y are local to the control; convert to page space for the rect tests.
    const float px = bounds.left + x, py = bounds.top + y;
    const int n = static_cast<int>(entries.size());
    const int r = RowAt(y);
    if (row) *row = r;
    if (r < 0 || r >= n || x < 0 || x >= bounds.right - bounds.left) return Hit::None;
    if (py < RowTop(r) || py >= RowTop(r) + kRowH) return Hit::None;
    if (r > 0 && RectHas(UpRect(r), px, py)) return Hit::Up;
    if (r < n - 1 && RectHas(DownRect(r), px, py)) return Hit::Down;
    return Hit::Row;
}

float OrderList::ComboWidth() const {
    const float width = bounds.right - bounds.left;
    return width >= 860 ? 210.0f : width < 530 ? 112.0f : 160.0f;
}

Rect OrderList::ComboRect(float rowTop) const {
    const float cy = rowTop + kControlY;
    const float right = bounds.right - kBtnRight - kBtn - 8.0f - kBtn - kComboGap;
    return Rect{right - ComboWidth(), cy - metric::kControlHeight * 0.5f, right, cy + metric::kControlHeight * 0.5f};
}

void OrderList::SyncCombos() {
    for (size_t i = 0; i < entries.size(); ++i)
        if (entries[i].combo) entries[i].combo->bounds = ComboRect(RowTop(i));
}

int OrderList::DropIndex() const {
    const int n = static_cast<int>(entries.size());
    return std::clamp(RowAt(dragY_), 0, std::max(0, n - 1));
}

void OrderList::OnHoverMove(float x, float y) {
    int row = -1;
    const Hit h = HitAt(x - bounds.left, y - bounds.top, &row);
    if (h != hoverHit_ || row != hoverRow_) {
        hoverHit_ = h;
        hoverRow_ = row;
        Invalidate();
    }
}

void OrderList::OnPress(float x, float y) {
    int row = -1;
    pressHit_ = HitAt(x - bounds.left, y - bounds.top, &row);
    pressRow_ = row;
    pressY_ = dragY_ = y - bounds.top;
    dragging_ = false;
    cancelled_ = false;
    if (row >= 0 && row < static_cast<int>(entries.size())) sel_ = row;
    Invalidate();
}

void OrderList::OnDrag(float x, float y) {
    (void)x;
    dragY_ = y - bounds.top;
    if (!cancelled_ && pressHit_ == Hit::Row && !dragging_ && std::fabs(dragY_ - pressY_) > 4.0f) dragging_ = true;
    Invalidate();
}

void OrderList::OnRelease(float x, float y, bool inside) {
    (void)inside;
    const bool wasCancelled = cancelled_;
    const bool wasDragging = dragging_;
    const Hit pressedHit = pressHit_;
    const int pressedRow = pressRow_;
    dragging_ = false;
    cancelled_ = false;
    pressHit_ = Hit::None;
    pressRow_ = -1;
    if (wasCancelled) {
        Invalidate();
        return;
    }
    if (wasDragging) {
        dragY_ = y - bounds.top;
        MoveEntry(pressedRow, DropIndex());
    } else if (pressedHit == Hit::Up || pressedHit == Hit::Down) {
        int row = -1;
        if (HitAt(x - bounds.left, y - bounds.top, &row) == pressedHit && row == pressedRow)
            MoveEntry(pressedRow, pressedHit == Hit::Up ? pressedRow - 1 : pressedRow + 1);
    }
    Invalidate();
}

bool OrderList::OnEscape() {
    if (!dragging_) return false;
    dragging_ = false;
    cancelled_ = true;
    Invalidate();
    return true;
}

bool OrderList::OnKey(UINT vk) {
    const int n = static_cast<int>(entries.size());
    int to = sel_;
    if (vk == VK_UP) to = sel_ - 1;
    else if (vk == VK_DOWN) to = sel_ + 1;
    else if (vk == VK_HOME) to = 0;
    else if (vk == VK_END) to = n - 1;
    else return false;
    if (to < 0 || to >= n || to == sel_) return false;
    sel_ = to;
    Invalidate();
    return true;
}

bool OrderList::OnAltKey(UINT vk) {
    if (vk == VK_UP) {
        MoveEntry(sel_, sel_ - 1);
        return true;
    }
    if (vk == VK_DOWN) {
        MoveEntry(sel_, sel_ + 1);
        return true;
    }
    return false;
}

void OrderList::Draw(Canvas& c, const Palette& p) {
    const Gfx& g = c.gfx();
    c.FillRound(bounds, metric::kCardRadius, p.cardFill);
    c.StrokeRound(bounds, metric::kCardRadius, p.cardStroke);
    const int n = static_cast<int>(entries.size());
    SyncCombos();
    const bool focusRow = focused;
    const int dragFrom = dragging_ ? pressRow_ : -1;

    auto pill = [&](const std::wstring& text, float rightEdge, float cy, const D2D1_COLOR_F& fill, const D2D1_COLOR_F& tc, bool outline = false) {
        const float w = g.MeasureWidth(text, Font::Caption) + 18.0f;
        const Rect r{rightEdge - w, cy - kPillH * 0.5f, rightEdge, cy + kPillH * 0.5f};
        c.FillRound(r, kPillH * 0.5f, fill);
        if (outline) c.StrokeRound(r, kPillH * 0.5f, p.ctrlStroke);
        c.Text(text, r, Font::Caption, tc, HAlign::Center);
        return r.left;
    };

    auto drawRow = [&](int i, float top, bool lifted) {
        const Entry& e = entries[static_cast<size_t>(i)];
        const Rect row{bounds.left + 1.0f, top, bounds.right - 1.0f, top + kRowH};
        const float cy = top + kControlY;
        const float width = bounds.right - bounds.left;
        if (lifted) {
            c.FillRound(Inflate(row, -3.0f), 6.0f, p.popupFill);
            c.StrokeRound(Inflate(row, -3.0f), 6.0f, p.accent, 2.0f);
        } else if (focusRow && i == sel_) {
            c.FillRound(Inflate(row, -3.0f), 6.0f, p.subtleSelected);
        } else if (hover && hoverHit_ != Hit::None && hoverRow_ == i) {
            c.FillRound(Inflate(row, -3.0f), 6.0f, p.subtleHover);
        }
        // Drag handle: two columns of three dots.
        const float hx = bounds.left + kPadL + 6.0f;
        for (int dx = -1; dx <= 1; dx += 2)
            for (int dy = -1; dy <= 1; ++dy) c.FillCircle(hx + static_cast<float>(dx) * 3.5f, cy + static_cast<float>(dy) * 7.0f, 1.6f, p.textSecondary);
        // Position number.
        const float nx = bounds.left + (width < 620 ? 48.0f : 62.0f);
        if (p.radius == 0.0f) c.FillRect(Rect{nx - 12.0f, cy - 12.0f, nx + 12.0f, cy + 12.0f}, p.accent);
        else c.FillCircle(nx, cy, 13.0f, p.accent);
        c.Text(std::to_wstring(i + 1), Rect{nx - 13.0f, cy - 13.0f, nx + 13.0f, cy + 13.0f}, Font::BodyStrong, p.textOnAccent,
               HAlign::Center);
        float tx = nx + 26.0f;
        if (width >= 640 && g.hasIcons() && e.icon != 0) {
            c.Icon(e.icon, Rect{tx, cy - 12.0f, tx + 24.0f, cy + 12.0f}, Font::Icon, p.text);
            tx += 24.0f + 14.0f;
        }
        // Buttons.
        const bool canUp = i > 0, canDown = i < n - 1;
        for (int b = 0; b < 2; ++b) {
            const bool up = b == 0;
            const bool can = up ? canUp : canDown;
            const Rect r = up ? UpRect(i) : DownRect(i);
            const Rect rr{r.left, cy - kBtn * 0.5f, r.right, cy + kBtn * 0.5f};
            const Hit me = up ? Hit::Up : Hit::Down;
            const bool hv = can && hover && hoverHit_ == me && hoverRow_ == i;
            const bool pr = can && pressed && pressHit_ == me && pressRow_ == i;
            const D2D1_COLOR_F fill = !can ? D2D1_COLOR_F{0, 0, 0, 0} : pr ? p.ctrlPressed : hv ? p.ctrlHover : p.ctrlFill;
            if (fill.a > 0.0f) {
                c.FillRound(rr, metric::kControlRadius, fill);
                c.StrokeRound(rr, metric::kControlRadius, p.ctrlStroke);
            }
            c.Chevron((rr.left + rr.right) * 0.5f, cy, 5.0f, can ? p.text : p.textDisabled, up);
        }
        // The stage's GPU combo box sits left of the buttons; it is drawn here so it follows the row (animation, drag).
        float edge = UpRect(i).left - 12.0f;
        if (e.combo) {
            const Rect rest = e.combo->bounds;
            e.combo->bounds = ComboRect(top);
            if (e.combo->visible) e.combo->Draw(c, p);
            e.combo->bounds = rest;
            edge = ComboRect(top).left - kComboGap;
        }
        // Badges, right to left, before the combo box.
        const float textMin = tx + 150.0f;
        if (!e.badge.empty()) {
            const float w = g.MeasureWidth(e.badge, Font::Caption) + 18.0f;
            if (edge - w > textMin) {
                edge = pill(e.badge, edge, cy, e.badgeOn ? p.success.fill : p.ctrlFill, e.badgeOn ? p.text : p.textSecondary, !e.badgeOn) - 8.0f;
            }
        }
        if (!e.note.empty()) {
            const float w = g.MeasureWidth(e.note, Font::Caption) + 18.0f;
            if (edge - w > textMin) edge = pill(e.note, edge, cy, p.warning.fill, p.text) - 8.0f;
        }
        const float right = edge - 4.0f;
        const float descH = std::min(34.0f, g.MeasureHeight(e.desc, Font::Caption, std::max(40.0f, right - tx)));
        const float by = cy - (20.0f + descH) * 0.5f;
        c.Text(e.name, Rect{tx, by, right, by + 20.0f}, Font::BodyStrong, p.text);
        c.Text(e.desc, Rect{tx, by + 20.0f, right, by + 20.0f + descH}, Font::Caption, p.textSecondary, HAlign::Left, true);
        const float y = top + 78.0f;
        const float left = bounds.left + (width < 620 ? 18.0f : 48.0f);
        const float end = bounds.right - kBtnRight;
        const float valueLeft = end - g.MeasureWidth(e.duration, Font::BodyStrong) - 4;
        const bool strip = e.badgeOn && valueLeft - left > 340;
        if (strip) DrawFrames(c, p, left + 16, y, e.generated, e.scaled);
        c.Text(e.frames, Rect{left + (strip ? 194.0f : 0.0f), y - 12, valueLeft - 6, y + 12},
               Font::Caption, p.textSecondary);
        c.Text(e.duration, Rect{valueLeft, y - 13, end, y + 13}, Font::BodyStrong,
               e.badgeOn ? p.text : p.textSecondary, HAlign::Right);
        if (focused && focusVisible && i == sel_ && !lifted) DrawFocus(c, p, row, 6.0f, -3.0f);
    };

    auto transfer = [&](float y, const std::wstring& text) {
        if (text.empty()) return;
        const Rect r{bounds.left + 2, y, bounds.right - 2, y + kCopyH};
        c.FillRect(r, p.warning.fill);
        c.Text(L"↓", Rect{r.left + 10, y, r.left + 34, r.bottom}, Font::BodyStrong, p.warning.icon, HAlign::Center);
        c.Text(text, Rect{r.left + 40, y, r.right - 14, r.bottom}, Font::Caption, p.text, HAlign::Right);
    };
    for (int i = 0; i < n; ++i) {
        const float y = bounds.top + RowStart(i);
        if (i > 0) c.Line(bounds.left + 1.0f, y, bounds.right - 1.0f, y, p.divider, 1.0f);
        transfer(y, entries[i].upload);
        transfer(RowTop(i) + kRowH, entries[i].download);
    }
    for (int i = 0; i < n; ++i) {
        if (i == dragFrom) {
            // Ghost of the dragged row's slot.
            c.FillRound(Rect{bounds.left + 4.0f, RowTop(i) + 3.0f, bounds.right - 4.0f,
                             RowTop(i) + kRowH - 3.0f},
                        6.0f, p.subtlePressed);
            continue;
        }
        float off = 0.0f;
        for (const auto& a : anim_)
            if (a.first == entries[static_cast<size_t>(i)].id) off = a.second;
        drawRow(i, RowTop(i) + off, false);
    }
    if (dragging_ && dragFrom >= 0 && dragFrom < n) {
        const float top = std::clamp(bounds.top + dragY_ - kRowH * 0.5f, bounds.top - 8.0f,
                                     bounds.bottom - kRowH + 8.0f);
        drawRow(dragFrom, top, true);
        // The insertion indicator is drawn last so the lifted row never hides it.
        const int to = DropIndex();
        const float lineY = bounds.top + RowStart(to > dragFrom ? to + 1 : to);
        const float ly = (to == dragFrom) ? -1.0f : lineY;
        if (ly >= 0.0f) {
            c.FillRound(Rect{bounds.left + 8.0f, ly - 1.5f, bounds.right - 8.0f, ly + 1.5f}, 1.5f, p.accent);
            c.FillCircle(bounds.left + 8.0f, ly, 4.0f, p.accent);
            c.FillCircle(bounds.right - 8.0f, ly, 4.0f, p.accent);
        }
    }
}

}  // namespace moonsr::app::ui
