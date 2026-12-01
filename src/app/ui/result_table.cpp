#include "result_table.h"

#include "view.h"

#include <algorithm>
#include <cmath>
#include <cwctype>

namespace moonsr::app::ui {

namespace {
constexpr float kPad = 16.0f;
constexpr float kGap = 16.0f;
constexpr float kHeaderH = 36.0f;
constexpr float kHeadingH = 36.0f;
}  // namespace

void ResultTable::SetRows(std::vector<Row> rows) {
    rows_ = std::move(rows);
    if (view) view->RequestLayout();
    Invalidate();
}

ResultTable::Columns ResultTable::ColumnsFor(const Gfx& g, float width) {
    Columns c{};
    c.time = std::ceil(std::max(g.MeasureWidth(L"Time per frame", Font::Caption), g.MeasureWidth(L"0000.00 ms", Font::Body))) + 4.0f;
    c.share = std::ceil(std::max(g.MeasureWidth(L"Share of the GPU", Font::Caption), 104.0f)) + 4.0f;
    c.name = std::max(80.0f, width - 2 * kPad - 2 * kGap - c.time - c.share);
    return c;
}

float ResultTable::RowHeight(const Gfx& g, const Row& r, float width, float* nameH) const {
    if (r.heading) return kHeadingH;
    const Columns c = ColumnsFor(g, width);
    const bool numbers = !r.time.empty();
    const float w = numbers ? c.name : width - 2 * kPad;
    const float nh = std::max(20.0f, std::ceil(g.MeasureHeight(r.name, Font::Body, w)));
    const float ih = r.note.empty() ? 0.0f : std::max(18.0f, std::ceil(g.MeasureHeight(r.note, Font::Caption, w)));
    if (nameH) *nameH = nh;
    return std::max(44.0f, nh + ih + 18.0f);
}

float ResultTable::HeightForWidth(const Gfx& g, float width) const {
    float h = kHeaderH;
    for (const Row& r : rows_) h += RowHeight(g, r, width, nullptr);
    return h + 4.0f;
}

void ResultTable::Draw(Canvas& c, const Palette& p) {
    const Gfx& g = c.gfx();
    const float width = RW(bounds);
    c.FillRound(bounds, metric::kCardRadius, p.cardFill);
    c.StrokeRound(bounds, metric::kCardRadius, p.cardStroke);
    const Columns col = ColumnsFor(g, width);
    const float x0 = bounds.left + kPad;
    const float shareR = bounds.right - kPad, shareL = shareR - col.share;
    const float timeR = shareL - kGap, timeL = timeR - col.time;
    float y = bounds.top;
    c.Text(L"Feature", Rect{x0, y, x0 + col.name, y + kHeaderH}, Font::Caption, p.textSecondary);
    c.Text(L"Time per frame", Rect{timeL, y, timeR, y + kHeaderH}, Font::Caption, p.textSecondary, HAlign::Right);
    c.Text(L"Share of the GPU", Rect{shareL, y, shareR, y + kHeaderH}, Font::Caption, p.textSecondary, HAlign::Right);
    y += kHeaderH;
    for (const Row& r : rows_) {
        float nameH = 20.0f;
        const float h = RowHeight(g, r, width, &nameH);
        c.Line(bounds.left + 1.0f, y, bounds.right - 1.0f, y, p.divider, 1.0f);
        if (r.heading) {
            std::wstring text = r.name;
            if (p.promptHeaders)
                for (wchar_t& ch : text) ch = static_cast<wchar_t>(std::towupper(ch));
            if (!p.retro) c.FillRect(Rect{bounds.left + 1.0f, y + 1.0f, bounds.right - 1.0f, y + h}, p.ctrlFill);
            c.Text(text, Rect{x0, y, shareR, y + h}, Font::BodyStrong, p.promptHeaders ? p.accent : p.text);
            y += h;
            continue;
        }
        const bool numbers = !r.time.empty();
        const float right = numbers ? x0 + col.name : shareR;
        const float block = nameH + (r.note.empty() ? 0.0f : h - 18.0f - nameH);
        const float top = r.note.empty() ? y + (h - block) * 0.5f : y + 9.0f;
        c.Text(r.name, Rect{x0, top, right, top + nameH}, Font::Body, numbers ? p.text : p.textSecondary, HAlign::Left, true);
        if (!r.note.empty()) c.Text(r.note, Rect{x0, top + nameH, right, y + h - 7.0f}, Font::Caption, p.textSecondary, HAlign::Left, true);
        if (numbers) {
            const float mid = y + h * 0.5f;
            c.Text(r.time, Rect{timeL, mid - 18.0f, timeR, mid + 8.0f}, Font::Body, p.text, HAlign::Right);
            c.Text(r.share, Rect{shareL, mid - 18.0f, shareR, mid + 8.0f}, Font::Body, p.text, HAlign::Right);
            const Rect rail{shareL, mid + 10.0f, shareR, mid + 14.0f};
            c.FillRound(rail, 2.0f, p.divider);
            const float part = static_cast<float>(std::clamp(r.percent / 100.0, 0.0, 1.0)) * RW(rail);
            if (part >= 1.0f) c.FillRound(Rect{rail.left, rail.top, rail.left + part, rail.bottom}, 2.0f, r.percent > 100.0 ? p.error.icon : p.accent);
        }
        y += h;
    }
}

void ProgressBar::Set(double fraction, const std::wstring& text) {
    fraction = std::clamp(fraction, 0.0, 1.0);
    if (fraction == fraction_ && text == text_) return;
    fraction_ = fraction;
    text_ = text;
    Invalidate();
}

void ProgressBar::Draw(Canvas& c, const Palette& p) {
    c.Text(text_, Rect{bounds.left, bounds.top, bounds.right, bounds.top + 24.0f}, Font::Caption, p.textSecondary);
    const Rect rail{bounds.left, bounds.top + 28.0f, bounds.right, bounds.top + 34.0f};
    c.FillRound(rail, 3.0f, p.divider);
    const float w = static_cast<float>(fraction_) * RW(rail);
    if (w >= 1.0f) c.FillRound(Rect{rail.left, rail.top, rail.left + w, rail.bottom}, 3.0f, p.accent);
}

}  // namespace moonsr::app::ui
