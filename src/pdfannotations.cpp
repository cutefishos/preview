// SPDX-FileCopyrightText: 2026 Reion Wong <reionwong@gmail.com>
// SPDX-License-Identifier: BSD-3-Clause

#include "pdfannotations.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <limits>
#include <string_view>

using namespace cutefish;

namespace {

double distToSegment(ui::PointF p, ui::PointF a, ui::PointF b)
{
    const double dx = b.x - a.x;
    const double dy = b.y - a.y;
    const double lenSq = dx * dx + dy * dy;
    if (lenSq <= 1e-9)
        return std::hypot(p.x - a.x, p.y - a.y);
    const double t = std::clamp(((p.x - a.x) * dx + (p.y - a.y) * dy) / lenSq, 0.0, 1.0);
    const double px = a.x + t * dx;
    const double py = a.y + t * dy;
    return std::hypot(p.x - px, p.y - py);
}

bool segmentsIntersect(ui::PointF a, ui::PointF b, ui::PointF c, ui::PointF d, double tol)
{
    if (distToSegment(a, c, d) <= tol || distToSegment(b, c, d) <= tol
        || distToSegment(c, a, b) <= tol || distToSegment(d, a, b) <= tol)
        return true;
    auto cross = [](ui::PointF o, ui::PointF p, ui::PointF q) {
        return (p.x - o.x) * (q.y - o.y) - (p.y - o.y) * (q.x - o.x);
    };
    const double d1 = cross(c, d, a);
    const double d2 = cross(c, d, b);
    const double d3 = cross(a, b, c);
    const double d4 = cross(a, b, d);
    return ((d1 > 0 && d2 < 0) || (d1 < 0 && d2 > 0)) && ((d3 > 0 && d4 < 0) || (d3 < 0 && d4 > 0));
}

bool segmentHitsRect(ui::PointF a, ui::PointF b, const ui::RectF& rect, double tol)
{
    const ui::RectF expanded = rect.adjusted(-tol, -tol, tol, tol);
    if (expanded.contains(a) || expanded.contains(b))
        return true;
    const ui::PointF tl {expanded.x, expanded.y};
    const ui::PointF tr {expanded.right(), expanded.y};
    const ui::PointF br {expanded.right(), expanded.bottom()};
    const ui::PointF bl {expanded.x, expanded.bottom()};
    return segmentsIntersect(a, b, tl, tr, 0) || segmentsIntersect(a, b, tr, br, 0)
           || segmentsIntersect(a, b, br, bl, 0) || segmentsIntersect(a, b, bl, tl, 0);
}

bool pointInTriangle(ui::PointF p, ui::PointF a, ui::PointF b, ui::PointF c)
{
    auto sign = [](ui::PointF p1, ui::PointF p2, ui::PointF p3) {
        return (p1.x - p3.x) * (p2.y - p3.y) - (p2.x - p3.x) * (p1.y - p3.y);
    };
    const double d1 = sign(p, a, b);
    const double d2 = sign(p, b, c);
    const double d3 = sign(p, c, a);
    const bool hasNeg = (d1 < 0) || (d2 < 0) || (d3 < 0);
    const bool hasPos = (d1 > 0) || (d2 > 0) || (d3 > 0);
    return !(hasNeg && hasPos);
}

std::string toLowerRoman(int number)
{
    if (number <= 0)
        return "i";
    static constexpr std::array<std::pair<int, const char*>, 13> numerals = {{
            {1000, "m"}, {900, "cm"}, {500, "d"}, {400, "cd"}, {100, "c"}, {90, "xc"}, {50, "l"},
            {40, "xl"},  {10, "x"},   {9, "ix"},  {5, "v"},    {4, "iv"},  {1, "i"},
    }};
    int n = std::min(number, 3999);
    std::string out;
    for (const auto& [val, sym] : numerals) {
        while (n >= val) {
            out += sym;
            n -= val;
        }
    }
    return out;
}

int parseLowerRoman(std::string_view sv)
{
    if (sv.empty())
        return 0;
    auto val = [](char c) -> int {
        switch (c) {
        case 'i': return 1;
        case 'v': return 5;
        case 'x': return 10;
        case 'l': return 50;
        case 'c': return 100;
        case 'd': return 500;
        case 'm': return 1000;
        default: return 0;
        }
    };
    int total = 0;
    for (size_t i = 0; i < sv.size(); ++i) {
        const int v = val(sv[i]);
        if (v == 0)
            return 0;
        const int next = (i + 1 < sv.size()) ? val(sv[i + 1]) : 0;
        if (next == 0 && i + 1 < sv.size())
            return 0;
        total += (v < next) ? -v : v;
    }
    if (total <= 0 || toLowerRoman(total) != sv)
        return 0;
    return total;
}

std::string toLowerAlpha(int number)
{
    if (number <= 0)
        return "a";
    std::string out;
    int n = number;
    while (n > 0) {
        --n;
        out.push_back(char('a' + (n % 26)));
        n /= 26;
    }
    std::reverse(out.begin(), out.end());
    return out;
}

int parseLowerAlpha(std::string_view sv)
{
    if (sv.empty() || sv.size() > 3)
        return 0;
    int total = 0;
    for (char c : sv) {
        if (c < 'a' || c > 'z')
            return 0;
        total = total * 26 + (c - 'a' + 1);
    }
    return total;
}

} // namespace

std::string formatListPrefix(TextAnnotation::ListStyle style, int index)
{
    const int n = std::max(1, index);
    switch (style) {
    case TextAnnotation::ListStyle::None:
        return {};
    case TextAnnotation::ListStyle::Bullet:
        return "\xE2\x80\xA2 ";
    case TextAnnotation::ListStyle::Decimal:
        return std::to_string(n) + ". ";
    case TextAnnotation::ListStyle::LowerAlpha:
        return toLowerAlpha(n) + ". ";
    case TextAnnotation::ListStyle::LowerRoman:
        return toLowerRoman(n) + ". ";
    }
    return {};
}

std::string_view matchListPrefix(std::string_view line, TextAnnotation::ListStyle preferredStyle,
                                 TextAnnotation::ListStyle* outStyle, int* outIndex)
{
    constexpr std::string_view kBullet = "\xE2\x80\xA2 ";
    if (line.size() >= kBullet.size() && line.compare(0, kBullet.size(), kBullet) == 0) {
        if (outStyle)
            *outStyle = TextAnnotation::ListStyle::Bullet;
        if (outIndex)
            *outIndex = 1;
        return line.substr(0, kBullet.size());
    }
    if (line.size() >= 2 && (line.compare(0, 2, "- ") == 0 || line.compare(0, 2, "* ") == 0)) {
        if (outStyle)
            *outStyle = TextAnnotation::ListStyle::Bullet;
        if (outIndex)
            *outIndex = 1;
        return line.substr(0, 2);
    }
    const size_t dot = line.find(". ");
    if (dot != std::string_view::npos && dot > 0 && dot <= 8) {
        const std::string_view token = line.substr(0, dot);
        const bool allDigits = std::all_of(token.begin(), token.end(),
                                           [](unsigned char c) { return std::isdigit(c) != 0; });
        if (allDigits) {
            try {
                const int val = std::stoi(std::string(token));
                if (val > 0) {
                    if (outStyle)
                        *outStyle = TextAnnotation::ListStyle::Decimal;
                    if (outIndex)
                        *outIndex = val;
                    return line.substr(0, dot + 2);
                }
            } catch (...) {
            }
        }
        const int roman = parseLowerRoman(token);
        const int alpha = parseLowerAlpha(token);
        if (preferredStyle == TextAnnotation::ListStyle::LowerRoman && roman > 0) {
            if (outStyle)
                *outStyle = TextAnnotation::ListStyle::LowerRoman;
            if (outIndex)
                *outIndex = roman;
            return line.substr(0, dot + 2);
        }
        if (preferredStyle == TextAnnotation::ListStyle::LowerAlpha && alpha > 0) {
            if (outStyle)
                *outStyle = TextAnnotation::ListStyle::LowerAlpha;
            if (outIndex)
                *outIndex = alpha;
            return line.substr(0, dot + 2);
        }
        // Heuristic when no preferred style is set: "i. " or multi-letter roman ("ii. ", "iv. ") -> Roman; single other letter -> Alpha.
        if (roman > 0 && (token == "i" || token.size() > 1)) {
            if (outStyle)
                *outStyle = TextAnnotation::ListStyle::LowerRoman;
            if (outIndex)
                *outIndex = roman;
            return line.substr(0, dot + 2);
        }
        if (alpha > 0) {
            if (outStyle)
                *outStyle = TextAnnotation::ListStyle::LowerAlpha;
            if (outIndex)
                *outIndex = alpha;
            return line.substr(0, dot + 2);
        }
    }
    if (outStyle)
        *outStyle = TextAnnotation::ListStyle::None;
    if (outIndex)
        *outIndex = 0;
    return {};
}

std::string applyListStyleToText(const std::string& text, TextAnnotation::ListStyle style)
{
    std::vector<std::string> lines;
    size_t start = 0;
    while (start <= text.size()) {
        const size_t nl = text.find('\n', start);
        if (nl == std::string::npos) {
            lines.push_back(text.substr(start));
            break;
        }
        lines.push_back(text.substr(start, nl - start));
        start = nl + 1;
    }

    std::string out;
    int itemIndex = 1;
    for (size_t i = 0; i < lines.size(); ++i) {
        if (i > 0)
            out.push_back('\n');
        const std::string_view pfx = matchListPrefix(lines[i], style);
        const std::string content = lines[i].substr(pfx.size());
        if (style == TextAnnotation::ListStyle::None) {
            out.append(content);
        } else if (lines.size() == 1 || !content.empty() || !pfx.empty()) {
            out.append(formatListPrefix(style, itemIndex++)).append(content);
        }
    }
    return out;
}

ui::RectF PdfAnnotation::bounds() const
{
    return std::visit(
            [](const auto& item) -> ui::RectF {
                using T = std::decay_t<decltype(item)>;
                if constexpr (std::is_same_v<T, InkAnnotation>) {
                    if (item.points.empty())
                        return {};
                    double minX = std::numeric_limits<double>::max();
                    double minY = std::numeric_limits<double>::max();
                    double maxX = std::numeric_limits<double>::lowest();
                    double maxY = std::numeric_limits<double>::lowest();
                    for (const ui::PointF& p : item.points) {
                        minX = std::min(minX, p.x);
                        minY = std::min(minY, p.y);
                        maxX = std::max(maxX, p.x);
                        maxY = std::max(maxY, p.y);
                    }
                    const double pad = item.strokeWidth * 0.5;
                    return {minX - pad, minY - pad, std::max(1.0, maxX - minX + item.strokeWidth),
                            std::max(1.0, maxY - minY + item.strokeWidth)};
                } else if constexpr (std::is_same_v<T, HighlightAnnotation>) {
                    if (item.rects.empty())
                        return {};
                    double minX = std::numeric_limits<double>::max();
                    double minY = std::numeric_limits<double>::max();
                    double maxX = std::numeric_limits<double>::lowest();
                    double maxY = std::numeric_limits<double>::lowest();
                    for (const ui::RectF& r : item.rects) {
                        minX = std::min(minX, r.x);
                        minY = std::min(minY, r.y);
                        maxX = std::max(maxX, r.right());
                        maxY = std::max(maxY, r.bottom());
                    }
                    return {minX, minY, maxX - minX, maxY - minY};
                } else if constexpr (std::is_same_v<T, TextAnnotation> || std::is_same_v<T, SignatureAnnotation>) {
                    return item.rect;
                } else if constexpr (std::is_same_v<T, ShapeAnnotation>) {
                    const double x = std::min(item.start.x, item.end.x);
                    const double y = std::min(item.start.y, item.end.y);
                    const double w = std::max(1.0, std::abs(item.end.x - item.start.x));
                    const double h = std::max(1.0, std::abs(item.end.y - item.start.y));
                    return {x, y, w, h};
                }
            },
            payload);
}

bool PdfAnnotation::hitTest(ui::PointF point, double tolerance) const
{
    return intersectsSegment(point, point, tolerance);
}

bool PdfAnnotation::intersectsSegment(ui::PointF a, ui::PointF b, double tolerance) const
{
    return std::visit(
            [a, b, tolerance](const auto& item) -> bool {
                using T = std::decay_t<decltype(item)>;
                if constexpr (std::is_same_v<T, InkAnnotation>) {
                    if (item.points.empty())
                        return false;
                    const double tol = tolerance + item.strokeWidth * 0.5;
                    if (item.points.size() == 1)
                        return distToSegment(item.points[0], a, b) <= tol;
                    for (size_t i = 1; i < item.points.size(); ++i) {
                        if (segmentsIntersect(a, b, item.points[i - 1], item.points[i], tol))
                            return true;
                    }
                    return false;
                } else if constexpr (std::is_same_v<T, HighlightAnnotation>) {
                    for (const ui::RectF& r : item.rects) {
                        if (segmentHitsRect(a, b, r, tolerance))
                            return true;
                    }
                    return false;
                } else if constexpr (std::is_same_v<T, TextAnnotation> || std::is_same_v<T, SignatureAnnotation>) {
                    return segmentHitsRect(a, b, item.rect, tolerance);
                } else if constexpr (std::is_same_v<T, ShapeAnnotation>) {
                    const double tol = tolerance + item.strokeWidth * 0.5;
                    if (item.kind == ShapeAnnotation::Kind::Arrow)
                        return segmentsIntersect(a, b, item.start, item.end, tol);
                    const ui::RectF rect {std::min(item.start.x, item.end.x), std::min(item.start.y, item.end.y),
                                          std::abs(item.end.x - item.start.x), std::abs(item.end.y - item.start.y)};
                    if (item.kind == ShapeAnnotation::Kind::Ellipse) {
                        const double rx = std::max(0.5, rect.width * 0.5);
                        const double ry = std::max(0.5, rect.height * 0.5);
                        const double cx = rect.x + rx;
                        const double cy = rect.y + ry;
                        const double minR = std::min(rx, ry);
                        const double normTol = tol / minR;
                        constexpr int kSamples = 16;
                        for (int s = 0; s <= kSamples; ++s) {
                            const double t = double(s) / kSamples;
                            const double px = a.x + (b.x - a.x) * t;
                            const double py = a.y + (b.y - a.y) * t;
                            const double d = std::hypot((px - cx) / rx, (py - cy) / ry);
                            if (item.filled ? d <= 1.0 + normTol : std::abs(d - 1.0) <= normTol)
                                return true;
                        }
                        return false;
                    }
                    if (item.kind == ShapeAnnotation::Kind::Triangle) {
                        const ui::PointF v0 {(rect.x + rect.right()) * 0.5, rect.y};
                        const ui::PointF v1 {rect.right(), rect.bottom()};
                        const ui::PointF v2 {rect.x, rect.bottom()};
                        if (item.filled && (pointInTriangle(a, v0, v1, v2) || pointInTriangle(b, v0, v1, v2)))
                            return true;
                        return segmentsIntersect(a, b, v0, v1, tol) || segmentsIntersect(a, b, v1, v2, tol)
                               || segmentsIntersect(a, b, v2, v0, tol);
                    }
                    if (item.filled)
                        return segmentHitsRect(a, b, rect, tolerance);
                    const ui::PointF tl {rect.x, rect.y};
                    const ui::PointF tr {rect.right(), rect.y};
                    const ui::PointF br {rect.right(), rect.bottom()};
                    const ui::PointF bl {rect.x, rect.bottom()};
                    return segmentsIntersect(a, b, tl, tr, tol) || segmentsIntersect(a, b, tr, br, tol)
                           || segmentsIntersect(a, b, br, bl, tol) || segmentsIntersect(a, b, bl, tl, tol);
                }
            },
            payload);
}

void PdfAnnotation::translate(ui::PointF delta)
{
    std::visit(
            [delta](auto& item) {
                using T = std::decay_t<decltype(item)>;
                if constexpr (std::is_same_v<T, InkAnnotation>) {
                    for (ui::PointF& p : item.points) {
                        p.x += delta.x;
                        p.y += delta.y;
                    }
                } else if constexpr (std::is_same_v<T, HighlightAnnotation>) {
                    for (ui::RectF& r : item.rects) {
                        r.x += delta.x;
                        r.y += delta.y;
                    }
                } else if constexpr (std::is_same_v<T, TextAnnotation> || std::is_same_v<T, SignatureAnnotation>) {
                    item.rect.x += delta.x;
                    item.rect.y += delta.y;
                } else if constexpr (std::is_same_v<T, ShapeAnnotation>) {
                    item.start.x += delta.x;
                    item.start.y += delta.y;
                    item.end.x += delta.x;
                    item.end.y += delta.y;
                }
            },
            payload);
}

void PdfAnnotation::setBounds(const ui::RectF& rect)
{
    std::visit(
            [&rect](auto& item) {
                using T = std::decay_t<decltype(item)>;
                if constexpr (std::is_same_v<T, TextAnnotation> || std::is_same_v<T, SignatureAnnotation>) {
                    item.rect = rect;
                } else if constexpr (std::is_same_v<T, ShapeAnnotation>) {
                    item.start = {rect.x, rect.y};
                    item.end = {rect.right(), rect.bottom()};
                }
            },
            payload);
}

bool PdfAnnotation::isResizable() const
{
    return std::holds_alternative<TextAnnotation>(payload) || std::holds_alternative<SignatureAnnotation>(payload)
           || std::holds_alternative<ShapeAnnotation>(payload);
}

bool PdfAnnotation::preservesAspectRatio() const
{
    return std::holds_alternative<SignatureAnnotation>(payload);
}

uint64_t PdfAnnotations::add(int page, AnnotationPayload payload)
{
    PdfAnnotation item;
    item.id = m_nextId++;
    item.page = page;
    item.payload = std::move(payload);
    const size_t index = m_items.size();
    m_items.push_back(item);

    Command cmd;
    cmd.type = Command::Type::Add;
    cmd.item = std::move(item);
    cmd.index = index;
    pushCommand(std::move(cmd));
    return m_items.back().id;
}

bool PdfAnnotations::remove(uint64_t id)
{
    for (size_t i = 0; i < m_items.size(); ++i) {
        if (m_items[i].id == id) {
            Command cmd;
            cmd.type = Command::Type::Remove;
            cmd.item = m_items[i];
            cmd.index = i;
            m_items.erase(m_items.begin() + ptrdiff_t(i));
            pushCommand(std::move(cmd));
            return true;
        }
    }
    return false;
}

bool PdfAnnotations::eraseAlong(int page, ui::PointF a, ui::PointF b, double tolerance)
{
    std::vector<Command> removed;
    for (ptrdiff_t i = ptrdiff_t(m_items.size()) - 1; i >= 0; --i) {
        if (m_items[size_t(i)].page == page && m_items[size_t(i)].intersectsSegment(a, b, tolerance)) {
            Command cmd;
            cmd.type = Command::Type::Remove;
            cmd.item = m_items[size_t(i)];
            cmd.index = size_t(i);
            removed.push_back(std::move(cmd));
            m_items.erase(m_items.begin() + i);
        }
    }
    if (removed.empty())
        return false;
    Command batch;
    batch.type = Command::Type::Batch;
    batch.children = std::move(removed);
    pushCommand(std::move(batch));
    return true;
}

void PdfAnnotations::beginBatch()
{
    ++m_batchDepth;
}

void PdfAnnotations::endBatch()
{
    if (m_batchDepth <= 0)
        return;
    --m_batchDepth;
    if (m_batchDepth == 0 && !m_batchCommands.empty()) {
        Command batch;
        batch.type = Command::Type::Batch;
        batch.children = std::move(m_batchCommands);
        m_batchCommands.clear();
        m_undo.push_back(std::move(batch));
        m_redo.clear();
        ++m_revision;
        changed.emit();
    }
}

bool PdfAnnotations::updateBounds(uint64_t id, const ui::RectF& before, const ui::RectF& after)
{
    PdfAnnotation* item = find(id);
    if (!item)
        return false;
    item->setBounds(after);
    if (before.x == after.x && before.y == after.y && before.width == after.width && before.height == after.height)
        return false;
    Command cmd;
    cmd.type = Command::Type::MoveResize;
    cmd.item.id = id;
    cmd.rectBefore = before;
    cmd.rectAfter = after;
    pushCommand(std::move(cmd));
    return true;
}

bool PdfAnnotations::updateText(uint64_t id, const std::string& text)
{
    PdfAnnotation* item = find(id);
    if (!item)
        return false;
    auto* note = std::get_if<TextAnnotation>(&item->payload);
    if (!note || note->text == text)
        return false;
    Command cmd;
    cmd.type = Command::Type::EditText;
    cmd.item.id = id;
    cmd.textBefore = note->text;
    cmd.textAfter = text;
    note->text = text;
    pushCommand(std::move(cmd));
    return true;
}

bool PdfAnnotations::updatePayload(uint64_t id, AnnotationPayload after)
{
    PdfAnnotation* item = find(id);
    if (!item)
        return false;
    Command cmd;
    cmd.type = Command::Type::EditPayload;
    cmd.item.id = id;
    cmd.payloadBefore = item->payload;
    cmd.payloadAfter = after;
    item->payload = std::move(after);
    pushCommand(std::move(cmd));
    return true;
}

void PdfAnnotations::setBoundsDirect(uint64_t id, const ui::RectF& rect)
{
    if (PdfAnnotation* item = find(id)) {
        item->setBounds(rect);
        changed.emit();
    }
}

const PdfAnnotation* PdfAnnotations::find(uint64_t id) const
{
    for (const PdfAnnotation& item : m_items) {
        if (item.id == id)
            return &item;
    }
    return nullptr;
}

PdfAnnotation* PdfAnnotations::find(uint64_t id)
{
    for (PdfAnnotation& item : m_items) {
        if (item.id == id)
            return &item;
    }
    return nullptr;
}

std::vector<const PdfAnnotation*> PdfAnnotations::forPage(int page) const
{
    std::vector<const PdfAnnotation*> result;
    for (const PdfAnnotation& item : m_items) {
        if (item.page == page)
            result.push_back(&item);
    }
    return result;
}

const PdfAnnotation* PdfAnnotations::hitTest(int page, ui::PointF point, double tolerance) const
{
    for (auto it = m_items.rbegin(); it != m_items.rend(); ++it) {
        if (it->page == page && it->hitTest(point, tolerance))
            return &(*it);
    }
    return nullptr;
}

void PdfAnnotations::undo()
{
    if (m_undo.empty())
        return;
    Command cmd = std::move(m_undo.back());
    m_undo.pop_back();
    apply(cmd, true);
    m_redo.push_back(std::move(cmd));
    --m_revision;
    changed.emit();
}

void PdfAnnotations::redo()
{
    if (m_redo.empty())
        return;
    Command cmd = std::move(m_redo.back());
    m_redo.pop_back();
    apply(cmd, false);
    m_undo.push_back(std::move(cmd));
    ++m_revision;
    changed.emit();
}

void PdfAnnotations::markSaved()
{
    m_savedRevision = m_revision;
    changed.emit();
}

void PdfAnnotations::clear()
{
    m_items.clear();
    m_undo.clear();
    m_redo.clear();
    m_batchDepth = 0;
    m_batchCommands.clear();
    m_revision = 0;
    m_savedRevision = 0;
    changed.emit();
}

void PdfAnnotations::pushCommand(Command cmd)
{
    if (m_batchDepth > 0) {
        m_batchCommands.push_back(std::move(cmd));
        changed.emit();
        return;
    }
    m_undo.push_back(std::move(cmd));
    m_redo.clear();
    ++m_revision;
    changed.emit();
}

void PdfAnnotations::apply(const Command& cmd, bool undo)
{
    switch (cmd.type) {
    case Command::Type::Add:
        if (undo) {
            m_items.erase(std::remove_if(m_items.begin(), m_items.end(),
                                         [&](const PdfAnnotation& a) { return a.id == cmd.item.id; }),
                          m_items.end());
        } else {
            const size_t pos = std::min(cmd.index, m_items.size());
            m_items.insert(m_items.begin() + ptrdiff_t(pos), cmd.item);
        }
        break;
    case Command::Type::Remove:
        if (undo) {
            const size_t pos = std::min(cmd.index, m_items.size());
            m_items.insert(m_items.begin() + ptrdiff_t(pos), cmd.item);
        } else {
            m_items.erase(std::remove_if(m_items.begin(), m_items.end(),
                                         [&](const PdfAnnotation& a) { return a.id == cmd.item.id; }),
                          m_items.end());
        }
        break;
    case Command::Type::MoveResize:
        if (PdfAnnotation* item = find(cmd.item.id))
            item->setBounds(undo ? cmd.rectBefore : cmd.rectAfter);
        break;
    case Command::Type::EditText:
        if (PdfAnnotation* item = find(cmd.item.id)) {
            if (auto* note = std::get_if<TextAnnotation>(&item->payload))
                note->text = undo ? cmd.textBefore : cmd.textAfter;
        }
        break;
    case Command::Type::EditPayload:
        if (PdfAnnotation* item = find(cmd.item.id))
            item->payload = undo ? cmd.payloadBefore : cmd.payloadAfter;
        break;
    case Command::Type::Batch:
        if (undo) {
            for (auto it = cmd.children.rbegin(); it != cmd.children.rend(); ++it)
                apply(*it, true);
        } else {
            for (const Command& child : cmd.children)
                apply(child, false);
        }
        break;
    }
}
