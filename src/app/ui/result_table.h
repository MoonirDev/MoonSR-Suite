// Result table and progress bar of the Benchmark page. Both follow the palette and work in every theme. Threading: UI
// thread only.
#pragma once

#include "controls.h"

#include <string>
#include <vector>

namespace moonsr::app::ui {

// Rows of "name, time, share" with a thin bar for the share. Name and note wrap; a row without numbers spans the width.
class ResultTable : public Control {
public:
    struct Row {
        bool heading = false;       // group title; only `name` is used
        std::wstring name, note;
        std::wstring time, share;   // both empty: the note explains why
        double percent = 0.0;
    };
    ResultTable() { focusable = false; interactive = false; }
    void SetRows(std::vector<Row> rows);
    const std::vector<Row>& rows() const { return rows_; }
    void Draw(Canvas& c, const Palette& p) override;
    float HeightForWidth(const Gfx& g, float width) const override;

private:
    struct Columns {
        float name, time, share; // widths
    };
    static Columns ColumnsFor(const Gfx& g, float width);
    float RowHeight(const Gfx& g, const Row& r, float width, float* nameH) const;
    std::vector<Row> rows_;
};

class ProgressBar : public Control {
public:
    ProgressBar() { focusable = false; interactive = false; }
    void Set(double fraction, const std::wstring& text);
    void Draw(Canvas& c, const Palette& p) override;
    float HeightForWidth(const Gfx&, float) const override { return 44.0f; }

private:
    double fraction_ = 0.0;
    std::wstring text_;
};

}  // namespace moonsr::app::ui
