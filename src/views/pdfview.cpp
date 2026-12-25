// SPDX-FileCopyrightText: 2026 Reion Wong <reionwong@gmail.com>
// SPDX-License-Identifier: BSD-3-Clause

#include "pdfview.h"

#include "base/strings.h"
#include "base/timer.h"
#include "ui/animation.h"
#include "ui/clipboard.h"
#include "ui/editable_text.h"
#include "ui/painter.h"
#include "ui/path.h"
#include "ui/scroll_bar.h"
#include "ui/text_layout.h"
#include "ui/theme.h"
#include "ui/window.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <tuple>

using namespace cutefish;
using namespace std::chrono_literals;

static constexpr int64_t kScaleSteps = 4096;
// Once the zoom stops this long, pages are rendered at it.
static constexpr auto kRestDelay = 150ms;
static constexpr double kDragDistance = 3;
static constexpr double kShadowSigma = 6;
static constexpr double kShadowOffset = 2;
// How far a page's shadow reaches past it.
static constexpr double kShadowReach = 3 * kShadowSigma + kShadowOffset;
static constexpr auto kAutoScrollInterval = 30ms;

static const ui::Color kPageColor {255, 255, 255, 255};
// Pages stay white in both modes, so these are the light ones.
static const ui::Color kSelectionColor = ui::Color::rgb(0x0A84FF).withAlpha(0.3);
static const ui::Color kMatchColor {255, 200, 0, 90};
static const ui::Color kCurrentMatchColor {255, 152, 0, 140};

static ui::RectF toRect(const base::RectF& rect)
{
    return {rect.x(), rect.y(), rect.width(), rect.height()};
}

// The rects of the characters from `first` to `last`, one per stretch of a line.
static std::vector<ui::RectF> rangeRects(const pdf::PageText& text, size_t first, size_t last)
{
    std::vector<ui::RectF> rects;
    last = std::min(last, text.characters.size());
    for (size_t i = first; i < last; ++i) {
        const base::RectF& box = text.characters[i].box;
        if (box.isEmpty())
            continue;
        const ui::RectF rect = toRect(box);
        if (!rects.empty()) {
            ui::RectF& line = rects.back();
            const double overlap = std::min(line.bottom(), rect.bottom()) - std::max(line.y, rect.y);
            if (overlap > 0.5 * std::min(line.height, rect.height) && rect.x >= line.x - 1
                && rect.x <= line.right() + rect.height) {
                const double left = std::min(line.x, rect.x);
                const double top = std::min(line.y, rect.y);
                line = {left, top, std::max(line.right(), rect.right()) - left,
                        std::max(line.bottom(), rect.bottom()) - top};
                continue;
            }
        }
        rects.push_back(rect);
    }
    return rects;
}

// Before or after the character nearest the point, by which half it is in;
// a character on the point's line wins over a nearer one above or below.
static size_t caretAt(const pdf::PageText& text, ui::PointF point)
{
    size_t best = text.characters.size();
    double bestDistance = std::numeric_limits<double>::max();
    for (size_t i = 0; i < text.characters.size(); ++i) {
        const base::RectF& box = text.characters[i].box;
        if (box.isEmpty())
            continue;
        const double dx = std::max({0.0, box.x() - point.x, point.x - box.right()});
        const double dy = std::max({0.0, box.y() - point.y, point.y - box.bottom()});
        const double distance = dy * 4 + dx;
        if (distance < bestDistance) {
            bestDistance = distance;
            best = i;
        }
    }
    if (best == text.characters.size())
        return 0;
    const base::RectF& box = text.characters[best].box;
    return point.x > box.x() + box.width() / 2 ? best + 1 : best;
}

static bool onCharacter(const pdf::PageText& text, ui::PointF point)
{
    return std::any_of(text.characters.begin(), text.characters.end(),
                       [point](const pdf::Character& character) { return toRect(character.box).contains(point); });
}

// The word, or run of spaces, around a character, by the word breaks text
// fields double click by, so CJK text gives its words and not whole runs.
static std::pair<size_t, size_t> wordAround(const pdf::PageText& text, size_t index)
{
    std::string utf8;
    std::vector<size_t> starts;
    for (const pdf::Character& character : text.characters) {
        starts.push_back(utf8.size());
        base::strings::appendUtf8(utf8, character.code ? character.code : U' ');
    }
    starts.push_back(utf8.size());
    ui::EditableText editable;
    editable.setText(utf8);
    const auto [start, end] = editable.wordAt(starts[std::min(index, text.characters.size())]);
    return {size_t(std::lower_bound(starts.begin(), starts.end(), start) - starts.begin()),
            size_t(std::lower_bound(starts.begin(), starts.end(), end) - starts.begin())};
}

static bool isLineBreak(char32_t code)
{
    return code == '\n' || code == '\r';
}

static bool opensOutside(const std::string& uri)
{
    std::string scheme;
    for (const char c : uri) {
        if (c == ':')
            break;
        scheme += base::strings::toAsciiLower(c);
    }
    return uri.size() > scheme.size() && (scheme == "http" || scheme == "https" || scheme == "mailto");
}

size_t PdfView::TileHash::operator()(const TileKey& key) const
{
    size_t hash = std::hash<int64_t>()(key.scale);
    for (const int part : {key.page, key.column, key.row})
        hash = hash * 1000003 ^ std::hash<int>()(part);
    return hash;
}

// The scrolled content: the pages, their tiles, matches and the selection.
// It takes the presses: selection, links and the context menu.
class PdfView::Canvas : public ui::View
{
public:
    explicit Canvas(PdfView* view)
        : m_view(view)
    {
        setTouchBehavior(ui::TouchBehavior::SelectText);
        m_autoScroll.setInterval(kAutoScrollInterval);
        m_autoScroll.onTimeout = [this] { autoScroll(); };
    }

    ui::SizeF sizeHint() const override
    {
        return {m_view->contentWidth(m_view->m_zoom), m_view->contentHeight(m_view->m_zoom)};
    }
    double heightForWidth(double) const override { return sizeHint().height; }
    bool acceptsPointer() const override { return true; }

    void updateCursor(ui::PointF content)
    {
        ui::CursorShape shape = ui::CursorShape::Default;
        PdfDocument* document = m_view->m_document;
        ui::PointF point;
        const int page = document ? m_view->pagePoint(content, &point) : -1;
        if (m_view->m_tool != AnnotationTool::Select) {
            if (page >= 0 && m_view->pageRect(page).contains(content - m_view->scrollPosition()))
                shape = m_view->m_tool == AnnotationTool::Text ? ui::CursorShape::Text : ui::CursorShape::Crosshair;
        } else if (page >= 0 && m_view->m_annotations) {
            if (handleAt(content, page) >= 0) {
                shape = ui::CursorShape::Move;
            } else if (const PdfAnnotation* ann = m_view->m_annotations->hitTest(page, point, 6.0 / m_view->m_zoom)) {
                (void)ann;
                shape = ui::CursorShape::Move;
            } else if (m_view->linkAt(content)) {
                shape = ui::CursorShape::Pointer;
            } else if (m_view->pageRect(page).contains(content - m_view->scrollPosition())) {
                const pdf::PageText* text = document->text(page, PdfWorker::Urgency::Near);
                if (text && onCharacter(*text, point))
                    shape = ui::CursorShape::Text;
            }
        } else if (page >= 0 && m_view->linkAt(content))
            shape = ui::CursorShape::Pointer;
        else if (page >= 0 && m_view->pageRect(page).contains(content - m_view->scrollPosition())) {
            const pdf::PageText* text = document->text(page, PdfWorker::Urgency::Near);
            if (text && onCharacter(*text, point))
                shape = ui::CursorShape::Text;
        }
        setCursorShape(shape);
    }

protected:
    void paint(ui::Painter& painter) override;
    void pointerPress(const ui::PointerEvent& event) override;
    void pointerMove(const ui::PointerEvent& event) override;
    void pointerRelease(const ui::PointerEvent& event) override;

private:
    // Where a press or a drag is, as a place in the text: false where the
    // page's text is not read yet.
    bool caret(ui::PointF content, TextPosition* position, const pdf::PageText** text = nullptr);

    // Dragging a selection past the view's top or bottom scrolls, faster the
    // further out, as text areas do.
    void autoScroll();
    int handleAt(ui::PointF content, int page) const;
    void paintAnnotation(ui::Painter& painter, const ui::RectF& content, const PdfAnnotation& ann) const;

    PdfView* m_view;
    bool m_pressed = false;
    bool m_dragged = false;
    bool m_selecting = false;
    ui::PointF m_pointerInWindow;
    base::Timer m_autoScroll;
    ui::PointF m_pressAt;
    std::optional<pdf::Link> m_pressedLink;

    // Active annotation interaction state.
    enum class DragMode { None, Draw, Highlight, Erase, Shape, MoveAnn, ResizeAnn };
    DragMode m_dragMode = DragMode::None;
    int m_dragPage = -1;
    ui::PointF m_dragStartPage;
    ui::PointF m_dragLastPage;
    std::vector<ui::PointF> m_liveInk;
    std::vector<ui::RectF> m_liveHighlight;
    ui::RectF m_annStartBounds;
    int m_resizeHandle = -1; // 0=TL, 1=TR, 2=BR, 3=BL
    TextPosition m_hlAnchor;
};

bool PdfView::Canvas::caret(ui::PointF content, TextPosition* position, const pdf::PageText** text)
{
    ui::PointF point;
    const int page = m_view->pagePoint(content, &point);
    const pdf::PageText* pageText = page >= 0 ? m_view->m_document->text(page, PdfWorker::Urgency::Now) : nullptr;
    if (!pageText)
        return false;
    *position = {page, caretAt(*pageText, point)};
    if (text)
        *text = pageText;
    return true;
}

void PdfView::Canvas::paint(ui::Painter& painter)
{
    PdfDocument* document = m_view->m_document;
    if (!document)
        return;
    const ui::PointF pan = m_view->scrollPosition();
    const double top = pan.y;
    const double bottom = pan.y + m_view->geometry().height;
    const double zoom = m_view->m_zoom;
    const int64_t sharp = std::llround(m_view->m_renderScale * kScaleSteps);
    const double line = 1 / painter.scale();
    const ui::Theme& theme = ui::Theme::current();
    const ui::Color edge = theme.text.withAlpha(theme.darkMode ? 0.1 : 0.075);
    const TextPosition start = m_view->selectionStart();
    const TextPosition end = m_view->selectionEnd();
    // The shadows first, each under its neighbours' edges as well.
    if (m_view->m_pageShadows) {
        const ui::Color shadow = ui::Color {0, 0, 0, 255}.withAlpha(theme.darkMode ? 0.4 : 0.12);
        for (int page = m_view->pageAt(std::max(0.0, top - kShadowReach)); page < document->pageCount(); ++page) {
            const ui::RectF rect = m_view->pageRect(page);
            const ui::RectF content {rect.x + pan.x, rect.y + pan.y, rect.width, rect.height};
            if (content.y > bottom + kShadowReach)
                break;
            if (content.bottom() >= top - kShadowReach)
                painter.drawShadow(content, 0, kShadowSigma, shadow, {0, kShadowOffset});
        }
    }
    for (int page = m_view->pageAt(top); page < document->pageCount(); ++page) {
        const ui::RectF rect = m_view->pageRect(page);
        const ui::RectF content {rect.x + pan.x, rect.y + pan.y, rect.width, rect.height};
        if (content.y > bottom)
            break;
        if (content.bottom() < top)
            continue;
        painter.fillRect(content.adjusted(-line, -line, line, line), edge);
        painter.fillRect(content, kPageColor);
        painter.save();
        painter.clip(content);
        if (const ui::RasterImage* thumbnail = document->anyThumbnail(page))
            painter.drawImage(thumbnail->skImage(), content);
        // Tiles of other zooms under those of this one, the coarsest first.
        std::vector<const Tile*> tiles;
        for (const Tile& tile : m_view->m_tiles) {
            if (tile.key.page == page)
                tiles.push_back(&tile);
        }
        std::stable_sort(tiles.begin(), tiles.end(), [sharp](const Tile* a, const Tile* b) {
            const bool aSharp = a->key.scale == sharp;
            const bool bSharp = b->key.scale == sharp;
            return aSharp != bSharp ? bSharp : !aSharp && a->scale < b->scale;
        });
        for (const Tile* tile : tiles) {
            const double factor = zoom / tile->scale;
            painter.drawImage(tile->image.skImage(),
                              {content.x + tile->key.column * kTileSize * factor,
                               content.y + tile->key.row * kTileSize * factor, tile->image.width() * factor,
                               tile->image.height() * factor});
        }
        const auto fill = [&](const ui::RectF& points, ui::Color color) {
            painter.fillRect({content.x + points.x * zoom, content.y + points.y * zoom, points.width * zoom,
                              points.height * zoom},
                             color);
        };
        if (const std::vector<pdf::Match>* matches = document->matches(page)) {
            for (size_t i = 0; i < matches->size(); ++i) {
                const bool current = page == m_view->m_matchPage && int(i) == m_view->m_matchIndex;
                for (const base::RectF& points : (*matches)[i].rects)
                    fill(toRect(points), current ? kCurrentMatchColor : kMatchColor);
            }
        }
        if (m_view->hasSelection() && page >= start.page && page <= end.page) {
            if (const pdf::PageText* text = document->text(page)) {
                const size_t first = page == start.page ? start.index : 0;
                const size_t last = page == end.page ? end.index : text->characters.size();
                for (const ui::RectF& points : rangeRects(*text, first, last))
                    fill(points, kSelectionColor);
            }
        }
        if (m_view->m_annotations) {
            for (const PdfAnnotation* ann : m_view->m_annotations->forPage(page))
                paintAnnotation(painter, content, *ann);
        }
        if (m_dragPage == page) {
            if (m_dragMode == DragMode::Draw && !m_liveInk.empty()) {
                ui::Path path;
                path.moveTo(content.x + m_liveInk[0].x * zoom, content.y + m_liveInk[0].y * zoom);
                for (size_t i = 1; i < m_liveInk.size(); ++i)
                    path.lineTo(content.x + m_liveInk[i].x * zoom, content.y + m_liveInk[i].y * zoom);
                if (m_liveInk.size() == 1)
                    path.lineTo(content.x + (m_liveInk[0].x + 0.1) * zoom, content.y + m_liveInk[0].y * zoom);
                painter.strokePath(path, m_view->m_strokeColor, m_view->m_strokeWidth * zoom, ui::LineCap::Round,
                                   ui::LineJoin::Round);
            } else if (m_dragMode == DragMode::Highlight) {
                const ui::Color hlColor = m_view->m_strokeColor.withAlpha(0.35);
                for (const ui::RectF& r : m_liveHighlight)
                    fill(r, hlColor);
            } else if (m_dragMode == DragMode::Shape) {
                PdfAnnotation preview;
                ShapeAnnotation shape;
                shape.kind = m_view->m_tool == AnnotationTool::Arrow ? ShapeAnnotation::Kind::Arrow
                                                                     : ShapeAnnotation::Kind::Rectangle;
                shape.start = m_dragStartPage;
                shape.end = m_dragLastPage;
                shape.color = m_view->m_strokeColor;
                shape.strokeWidth = m_view->m_strokeWidth;
                preview.payload = shape;
                paintAnnotation(painter, content, preview);
            }
        }
        painter.restore();
    }
}

int PdfView::Canvas::handleAt(ui::PointF content, int page) const
{
    if (!m_view->m_annotations || m_view->m_selectedAnnotation == 0)
        return -1;
    const PdfAnnotation* ann = m_view->m_annotations->find(m_view->m_selectedAnnotation);
    if (!ann || ann->page != page || !ann->isResizable())
        return -1;
    const ui::RectF pr = m_view->pageRect(page);
    const ui::PointF pan = m_view->scrollPosition();
    const double zoom = m_view->m_zoom;
    const ui::RectF b = ann->bounds();
    const ui::RectF box {pr.x + pan.x + b.x * zoom, pr.y + pan.y + b.y * zoom, b.width * zoom, b.height * zoom};
    const ui::PointF corners[4] = {
            {box.x, box.y},
            {box.right(), box.y},
            {box.right(), box.bottom()},
            {box.x, box.bottom()},
    };
    for (int i = 0; i < 4; ++i) {
        if (std::hypot(content.x - corners[i].x, content.y - corners[i].y) <= 8.0)
            return i;
    }
    return -1;
}

void PdfView::Canvas::paintAnnotation(ui::Painter& painter, const ui::RectF& content, const PdfAnnotation& ann) const
{
    const double zoom = m_view->m_zoom;
    std::visit(
            [&](const auto& item) {
                using T = std::decay_t<decltype(item)>;
                if constexpr (std::is_same_v<T, InkAnnotation>) {
                    if (item.points.empty())
                        return;
                    ui::Path path;
                    path.moveTo(content.x + item.points[0].x * zoom, content.y + item.points[0].y * zoom);
                    for (size_t i = 1; i < item.points.size(); ++i)
                        path.lineTo(content.x + item.points[i].x * zoom, content.y + item.points[i].y * zoom);
                    if (item.points.size() == 1)
                        path.lineTo(content.x + (item.points[0].x + 0.1) * zoom, content.y + item.points[0].y * zoom);
                    painter.strokePath(path, item.color, item.strokeWidth * zoom, ui::LineCap::Round,
                                       ui::LineJoin::Round);
                } else if constexpr (std::is_same_v<T, HighlightAnnotation>) {
                    for (const ui::RectF& r : item.rects) {
                        painter.fillRect({content.x + r.x * zoom, content.y + r.y * zoom, r.width * zoom,
                                          r.height * zoom},
                                         item.color);
                    }
                } else if constexpr (std::is_same_v<T, ShapeAnnotation>) {
                    const ui::PointF a {content.x + item.start.x * zoom, content.y + item.start.y * zoom};
                    const ui::PointF b {content.x + item.end.x * zoom, content.y + item.end.y * zoom};
                    ui::Path path;
                    if (item.kind == ShapeAnnotation::Kind::Rectangle) {
                        const double x = std::min(a.x, b.x);
                        const double y = std::min(a.y, b.y);
                        path.addRect({x, y, std::abs(b.x - a.x), std::abs(b.y - a.y)});
                    } else {
                        path.moveTo(a);
                        path.lineTo(b);
                        const double dx = b.x - a.x;
                        const double dy = b.y - a.y;
                        const double len = std::hypot(dx, dy);
                        if (len > 1.0) {
                            const double ux = dx / len;
                            const double uy = dy / len;
                            const double head = std::max(8.0, item.strokeWidth * 3.5) * zoom;
                            const double wing = head * 0.5;
                            path.moveTo(b);
                            path.lineTo(b.x - ux * head - uy * wing, b.y - uy * head + ux * wing);
                            path.moveTo(b);
                            path.lineTo(b.x - ux * head + uy * wing, b.y - uy * head - ux * wing);
                        }
                    }
                    painter.strokePath(path, item.color, item.strokeWidth * zoom, ui::LineCap::Round,
                                       ui::LineJoin::Round);
                } else if constexpr (std::is_same_v<T, TextAnnotation>) {
                    const ui::RectF box {content.x + item.rect.x * zoom, content.y + item.rect.y * zoom,
                                         item.rect.width * zoom, item.rect.height * zoom};
                    if (!item.text.empty()) {
                        ui::TextLayout layout(item.text, ui::FontSpec {"sans-serif", item.fontSize * zoom},
                                              painter.scale(), false);
                        layout.setWrap(ui::TextLayout::Wrap::WordOrAnywhere);
                        layout.setDefaultColor(item.color);
                        const double lineWidth = std::max(10.0, box.width - 8.0 * zoom);
                        layout.beginLayout();
                        double ly = 0;
                        while (true) {
                            const int idx = layout.createLine(lineWidth, {0, ly});
                            if (idx < 0)
                                break;
                            const auto& line = layout.lineAt(idx);
                            ly += line.ascent + line.descent + 2.0 * zoom;
                        }
                        layout.endLayout();
                        layout.draw(painter, {box.x + 4.0 * zoom, box.y + 2.0 * zoom});
                    }
                } else if constexpr (std::is_same_v<T, SignatureAnnotation>) {
                    if (!item.raster.isNull()) {
                        const ui::RectF box {content.x + item.rect.x * zoom, content.y + item.rect.y * zoom,
                                             item.rect.width * zoom, item.rect.height * zoom};
                        painter.drawImage(item.raster.skImage(), box);
                    }
                }
            },
            ann.payload);

    if (ann.id != 0 && ann.id == m_view->m_selectedAnnotation) {
        const ui::RectF b = ann.bounds();
        const ui::RectF box {content.x + b.x * zoom, content.y + b.y * zoom, b.width * zoom, b.height * zoom};
        const ui::Color accent = ui::Color::rgb(0x0A84FF);
        painter.strokeRoundedRect(box, 2, accent, 1);
        if (ann.isResizable()) {
            const ui::PointF corners[4] = {
                    {box.x, box.y},
                    {box.right(), box.y},
                    {box.right(), box.bottom()},
                    {box.x, box.bottom()},
            };
            for (const ui::PointF& c : corners) {
                const ui::RectF hr {c.x - 4, c.y - 4, 8, 8};
                painter.fillRect(hr, ui::Color {255, 255, 255, 255});
                painter.strokeRoundedRect(hr, 1, accent, 1);
            }
        }
    }
}

void PdfView::Canvas::pointerPress(const ui::PointerEvent& event)
{
    if (!m_view->m_document)
        return;
    if (event.button == ui::MouseButton::Right) {
        const pdf::Link* link = m_view->linkAt(event.position);
        if (m_view->onContextMenuRequested)
            m_view->onContextMenuRequested(mapToWindow(event.position), link ? link->uri : std::string());
        return;
    }
    if (event.button != ui::MouseButton::Left)
        return;
    m_pressed = true;
    m_dragged = false;
    m_pressAt = event.position;
    m_dragMode = DragMode::None;
    m_dragPage = -1;

    ui::PointF pagePt;
    const int page = m_view->pagePoint(event.position, &pagePt);
    const ui::SizeF pageSize = page >= 0 ? m_view->m_document->pageSizes()[size_t(page)] : ui::SizeF {};
    const auto clampToPage = [&](ui::PointF p) -> ui::PointF {
        return {std::clamp(p.x, 0.0, pageSize.width), std::clamp(p.y, 0.0, pageSize.height)};
    };

    if (m_view->m_tool != AnnotationTool::Select) {
        m_view->clearSelection();
        m_view->selectAnnotation(0);
        if (page < 0)
            return;
        m_dragPage = page;
        m_dragStartPage = m_dragLastPage = clampToPage(pagePt);
        switch (m_view->m_tool) {
        case AnnotationTool::Draw:
            m_dragMode = DragMode::Draw;
            m_liveInk = {m_dragStartPage};
            requestPaint();
            return;
        case AnnotationTool::Highlight:
            m_dragMode = DragMode::Highlight;
            m_liveHighlight.clear();
            caret(event.position, &m_hlAnchor);
            requestPaint();
            return;
        case AnnotationTool::Eraser:
            m_dragMode = DragMode::Erase;
            if (m_view->m_annotations) {
                m_view->m_annotations->beginBatch();
                m_view->m_annotations->eraseAlong(page, m_dragStartPage, m_dragStartPage, 8.0 / m_view->m_zoom);
            }
            return;
        case AnnotationTool::Rectangle:
        case AnnotationTool::Arrow:
            m_dragMode = DragMode::Shape;
            requestPaint();
            return;
        case AnnotationTool::Text: {
            m_pressed = false;
            const double w = std::min(180.0, std::max(60.0, pageSize.width - m_dragStartPage.x - 8.0));
            const double h = 36.0;
            const ui::RectF r {std::min(m_dragStartPage.x, std::max(0.0, pageSize.width - w)),
                               std::min(m_dragStartPage.y, std::max(0.0, pageSize.height - h)), w, h};
            if (m_view->onTextAnnotationRequested)
                m_view->onTextAnnotationRequested(page, r, 0);
            return;
        }
        case AnnotationTool::Select:
            break;
        }
    }

    if (page >= 0 && m_view->m_annotations) {
        const int handle = handleAt(event.position, page);
        if (handle >= 0) {
            const PdfAnnotation* ann = m_view->m_annotations->find(m_view->m_selectedAnnotation);
            m_dragMode = DragMode::ResizeAnn;
            m_dragPage = page;
            m_resizeHandle = handle;
            m_annStartBounds = ann->bounds();
            m_dragStartPage = m_dragLastPage = pagePt;
            return;
        }
        if (const PdfAnnotation* ann = m_view->m_annotations->hitTest(page, pagePt, 6.0 / m_view->m_zoom)) {
            m_view->selectAnnotation(ann->id);
            if (event.clickCount >= 2 && std::holds_alternative<TextAnnotation>(ann->payload)
                && m_view->onTextAnnotationRequested) {
                m_pressed = false;
                m_view->onTextAnnotationRequested(page, ann->bounds(), ann->id);
                return;
            }
            m_dragMode = DragMode::MoveAnn;
            m_dragPage = page;
            m_annStartBounds = ann->bounds();
            m_dragStartPage = m_dragLastPage = pagePt;
            return;
        }
    }
    m_view->selectAnnotation(0);

    const pdf::Link* link = m_view->linkAt(event.position);
    const bool selecting = event.device == ui::PointerDevice::TouchScreen && event.clickCount > 1;
    m_pressedLink = link && !selecting ? std::optional<pdf::Link>(*link) : std::nullopt;
    TextPosition position;
    const pdf::PageText* text = nullptr;
    m_selecting = caret(event.position, &position, &text);
    if (!m_selecting) {
        m_view->clearSelection();
        return;
    }
    const std::vector<pdf::Character>& characters = text->characters;
    size_t first = position.index;
    size_t last = position.index;
    if (event.clickCount == 2 && !characters.empty()) {
        std::tie(first, last) = wordAround(*text, position.index);
    } else if (event.clickCount >= 3) {
        while (first > 0 && !isLineBreak(characters[first - 1].code))
            --first;
        while (last < characters.size() && !isLineBreak(characters[last].code))
            ++last;
    }
    if (event.clickCount == 1 && (event.modifiers & ui::ShiftModifier) && m_view->hasSelection())
        m_view->setSelection(m_view->m_anchor, position);
    else
        m_view->setSelection({position.page, first}, {position.page, last});
}

void PdfView::Canvas::pointerMove(const ui::PointerEvent& event)
{
    if (!m_pressed)
        return;
    if (std::hypot(event.position.x - m_pressAt.x, event.position.y - m_pressAt.y) > kDragDistance)
        m_dragged = true;

    if (m_dragMode != DragMode::None && m_dragPage >= 0 && m_view->m_document) {
        const ui::RectF pr = m_view->pageRect(m_dragPage);
        const ui::PointF pan = m_view->scrollPosition();
        const double zoom = m_view->m_zoom;
        const ui::SizeF pageSize = m_view->m_document->pageSizes()[size_t(m_dragPage)];
        ui::PointF pagePt {(event.position.x - (pr.x + pan.x)) / zoom, (event.position.y - (pr.y + pan.y)) / zoom};
        pagePt.x = std::clamp(pagePt.x, 0.0, pageSize.width);
        pagePt.y = std::clamp(pagePt.y, 0.0, pageSize.height);

        switch (m_dragMode) {
        case DragMode::Draw:
            if (std::hypot(pagePt.x - m_dragLastPage.x, pagePt.y - m_dragLastPage.y) >= 1.5 / zoom) {
                m_liveInk.push_back(pagePt);
                m_dragLastPage = pagePt;
                requestPaint();
            }
            return;
        case DragMode::Highlight: {
            m_dragLastPage = pagePt;
            m_liveHighlight.clear();
            TextPosition pos;
            if (caret(event.position, &pos) && pos.page == m_dragPage && m_hlAnchor.page == m_dragPage
                && pos.index != m_hlAnchor.index) {
                if (const pdf::PageText* text = m_view->m_document->text(m_dragPage)) {
                    const size_t first = std::min(m_hlAnchor.index, pos.index);
                    const size_t last = std::max(m_hlAnchor.index, pos.index);
                    m_liveHighlight = rangeRects(*text, first, last);
                }
            }
            if (m_liveHighlight.empty()) {
                const double x = std::min(m_dragStartPage.x, pagePt.x);
                const double y = std::min(m_dragStartPage.y, pagePt.y);
                const double w = std::abs(pagePt.x - m_dragStartPage.x);
                const double h = std::max(10.0, std::abs(pagePt.y - m_dragStartPage.y));
                if (w > 2.0)
                    m_liveHighlight.push_back({x, y, w, h});
            }
            requestPaint();
            return;
        }
        case DragMode::Erase:
            if (m_view->m_annotations)
                m_view->m_annotations->eraseAlong(m_dragPage, m_dragLastPage, pagePt, 8.0 / zoom);
            m_dragLastPage = pagePt;
            return;
        case DragMode::Shape:
            m_dragLastPage = pagePt;
            requestPaint();
            return;
        case DragMode::MoveAnn:
            if (m_view->m_annotations && m_view->m_selectedAnnotation != 0) {
                const double dx = pagePt.x - m_dragStartPage.x;
                const double dy = pagePt.y - m_dragStartPage.y;
                ui::RectF r = m_annStartBounds;
                r.x = std::clamp(r.x + dx, 0.0, std::max(0.0, pageSize.width - r.width));
                r.y = std::clamp(r.y + dy, 0.0, std::max(0.0, pageSize.height - r.height));
                m_view->m_annotations->setBoundsDirect(m_view->m_selectedAnnotation, r);
            }
            return;
        case DragMode::ResizeAnn:
            if (m_view->m_annotations && m_view->m_selectedAnnotation != 0) {
                const PdfAnnotation* ann = m_view->m_annotations->find(m_view->m_selectedAnnotation);
                if (!ann)
                    return;
                ui::RectF r = m_annStartBounds;
                const double minDim = 16.0;
                double left = r.x;
                double top = r.y;
                double right = r.right();
                double bottom = r.bottom();
                if (m_resizeHandle == 0 || m_resizeHandle == 3)
                    left = std::min(pagePt.x, right - minDim);
                if (m_resizeHandle == 1 || m_resizeHandle == 2)
                    right = std::max(pagePt.x, left + minDim);
                if (m_resizeHandle == 0 || m_resizeHandle == 1)
                    top = std::min(pagePt.y, bottom - minDim);
                if (m_resizeHandle == 2 || m_resizeHandle == 3)
                    bottom = std::max(pagePt.y, top + minDim);
                if (ann->preservesAspectRatio() && m_annStartBounds.height > 0) {
                    const double aspect = m_annStartBounds.width / m_annStartBounds.height;
                    const double newW = right - left;
                    const double newH = newW / aspect;
                    if (m_resizeHandle == 0 || m_resizeHandle == 1)
                        top = bottom - newH;
                    else
                        bottom = top + newH;
                }
                m_view->m_annotations->setBoundsDirect(m_view->m_selectedAnnotation,
                                                       {left, top, right - left, bottom - top});
            }
            return;
        case DragMode::None:
            break;
        }
    }

    TextPosition position;
    if (m_dragged && m_selecting && caret(event.position, &position))
        m_view->setSelection(m_view->m_anchor, position);
    m_pointerInWindow = mapToWindow(event.position);
    const double y = m_view->mapFromWindow(m_pointerInWindow).y;
    const bool outside = y < m_view->m_topInset || y > m_view->geometry().height;
    if (!m_dragged || !m_selecting || !outside)
        m_autoScroll.stop();
    else if (!m_autoScroll.isActive())
        m_autoScroll.start();
}

void PdfView::Canvas::autoScroll()
{
    const double y = m_view->mapFromWindow(m_pointerInWindow).y;
    const double top = m_view->m_topInset;
    const double height = m_view->geometry().height;
    const double dy = y < top ? y - top : y > height ? y - height : 0;
    if (!m_pressed || !m_selecting || dy == 0) {
        m_autoScroll.stop();
        return;
    }
    const ui::PointF scrolled = m_view->scrollPosition();
    m_view->setScrollPosition({scrolled.x, scrolled.y + dy / 2});
    // The content moved under a still pointer.
    TextPosition position;
    if (caret(mapFromWindow(m_pointerInWindow), &position))
        m_view->setSelection(m_view->m_anchor, position);
}

void PdfView::Canvas::pointerRelease(const ui::PointerEvent& event)
{
    if (!m_pressed)
        return;
    m_pressed = false;
    m_autoScroll.stop();

    if (m_dragMode != DragMode::None) {
        const DragMode mode = m_dragMode;
        const int page = m_dragPage;
        m_dragMode = DragMode::None;
        m_dragPage = -1;
        if (m_view->m_annotations && page >= 0) {
            switch (mode) {
            case DragMode::Draw:
                if (!m_liveInk.empty()) {
                    InkAnnotation ink;
                    ink.points = std::move(m_liveInk);
                    ink.color = m_view->m_strokeColor;
                    ink.strokeWidth = m_view->m_strokeWidth;
                    m_view->m_annotations->add(page, std::move(ink));
                }
                m_liveInk.clear();
                break;
            case DragMode::Highlight:
                if (!m_liveHighlight.empty()) {
                    HighlightAnnotation hl;
                    hl.rects = std::move(m_liveHighlight);
                    hl.color = m_view->m_strokeColor.withAlpha(0.35);
                    m_view->m_annotations->add(page, std::move(hl));
                }
                m_liveHighlight.clear();
                break;
            case DragMode::Erase:
                m_view->m_annotations->endBatch();
                break;
            case DragMode::Shape:
                if (std::hypot(m_dragLastPage.x - m_dragStartPage.x, m_dragLastPage.y - m_dragStartPage.y) > 2.0) {
                    ShapeAnnotation shape;
                    shape.kind = m_view->m_tool == AnnotationTool::Arrow ? ShapeAnnotation::Kind::Arrow
                                                                         : ShapeAnnotation::Kind::Rectangle;
                    shape.start = m_dragStartPage;
                    shape.end = m_dragLastPage;
                    shape.color = m_view->m_strokeColor;
                    shape.strokeWidth = m_view->m_strokeWidth;
                    const uint64_t id = m_view->m_annotations->add(page, std::move(shape));
                    m_view->selectAnnotation(id);
                }
                break;
            case DragMode::MoveAnn:
            case DragMode::ResizeAnn:
                if (const PdfAnnotation* ann = m_view->m_annotations->find(m_view->m_selectedAnnotation))
                    m_view->m_annotations->updateBounds(ann->id, m_annStartBounds, ann->bounds());
                break;
            case DragMode::None:
                break;
            }
        }
        requestPaint();
        return;
    }

    if (m_dragged || !m_pressedLink)
        return;
    const pdf::Link* link = m_view->linkAt(event.position);
    if (link && toRect(link->area) == toRect(m_pressedLink->area)) {
        m_view->clearSelection();
        m_view->followLink(*link);
    }
}

PdfView::PdfView()
{
    setScrollDirections(true, true);
    setClipsChildren(true);
    setTracksHover(true);
    m_canvas = setContent<Canvas>(this);

    m_restTimer.setSingleShot(true);
    m_restTimer.setInterval(kRestDelay);
    m_restTimer.onTimeout = [this] { rest(); };
}

PdfView::~PdfView() = default;

void PdfView::setDocument(PdfDocument* document)
{
    m_subscriptions.clear();
    m_pendingTiles.clear();
    m_tilesAsked.clear();
    m_tiles.clear();
    m_tileIndex.clear();
    m_tileBytes = 0;
    m_document = document;
    m_heightsBefore.clear();
    m_widest = 0;
    m_anchor = m_focus = {};
    m_matchPage = m_matchIndex = -1;
    m_currentPage = 0;
    m_fitted = true;
    m_renderScale = 0;
    if (document) {
        double height = 0;
        for (const ui::SizeF& size : document->pageSizes()) {
            m_heightsBefore.push_back(height);
            height += size.height;
            m_widest = std::max(m_widest, size.width);
        }
        m_heightsBefore.push_back(height);
        m_subscriptions.push_back(document->pageDataChanged.connect([this](int) { m_canvas->requestPaint(); }));
        m_subscriptions.push_back(document->thumbnailChanged.connect([this](int) { m_canvas->requestPaint(); }));
        m_subscriptions.push_back(document->searchChanged.connect([this] { m_canvas->requestPaint(); }));
    }
    m_zoom = fitZoom();
    m_lastSize = {};
    m_canvas->requestLayout();
    requestLayout();
    setScrollPosition({0, 0});
}

void PdfView::setPageShadows(bool shadows)
{
    if (shadows == m_pageShadows)
        return;
    m_pageShadows = shadows;
    m_canvas->requestPaint();
}

void PdfView::setTopInset(double inset)
{
    if (inset == m_topInset)
        return;
    m_topInset = inset;
    setVerticalBarPadding(inset + ui::ScrollBar::inset, ui::ScrollBar::inset);
    m_canvas->requestLayout();
    requestLayout();
}

double PdfView::ratio() const
{
    return window() && window()->scale() > 0 ? window()->scale() : 1;
}

double PdfView::snap(double value) const
{
    return std::round(value * ratio()) / ratio();
}

double PdfView::fitZoom() const
{
    const double width = geometry().width - 2 * kMargin;
    if (m_widest <= 0 || width <= 0)
        return 1;
    return width / m_widest;
}

double PdfView::minimumZoom() const
{
    return std::min(fitZoom(), 1.0);
}

double PdfView::pageTop(int page, double zoom) const
{
    return m_topInset + kMargin + m_heightsBefore[size_t(page)] * zoom + page * kPageGap;
}

double PdfView::pageLeft(int page, double zoom) const
{
    return (contentWidth(zoom) - m_document->pageSizes()[size_t(page)].width * zoom) / 2;
}

double PdfView::contentWidth(double zoom) const
{
    return std::max(geometry().width, m_widest * zoom + 2 * kMargin);
}

double PdfView::contentHeight(double zoom) const
{
    if (!m_document)
        return geometry().height;
    const int count = m_document->pageCount();
    return std::max(geometry().height,
                    m_topInset + 2 * kMargin + m_heightsBefore.back() * zoom + (count - 1) * kPageGap);
}

int PdfView::pageAt(double y) const
{
    if (!m_document || m_document->pageCount() == 0)
        return 0;
    int low = 0;
    int high = m_document->pageCount() - 1;
    while (low < high) {
        const int middle = (low + high + 1) / 2;
        if (pageTop(middle, m_zoom) <= y)
            low = middle;
        else
            high = middle - 1;
    }
    return low;
}

int PdfView::pagePoint(ui::PointF content, ui::PointF* point) const
{
    if (!m_document || m_document->pageCount() == 0)
        return -1;
    int page = pageAt(content.y);
    // In the gap under a page, the next one is nearer.
    const double bottom = pageTop(page, m_zoom) + m_document->pageSizes()[size_t(page)].height * m_zoom;
    if (content.y > bottom + kPageGap / 2 && page + 1 < m_document->pageCount())
        ++page;
    *point = {(content.x - snap(pageLeft(page, m_zoom))) / m_zoom, (content.y - snap(pageTop(page, m_zoom))) / m_zoom};
    return page;
}

ui::RectF PdfView::pageRect(int page) const
{
    if (!m_document || page < 0 || page >= m_document->pageCount())
        return {};
    const ui::SizeF size = m_document->pageSizes()[size_t(page)];
    const ui::PointF pan = scrollPosition();
    return {snap(pageLeft(page, m_zoom)) - pan.x, snap(pageTop(page, m_zoom)) - pan.y, size.width * m_zoom,
            size.height * m_zoom};
}

ui::PointF PdfView::viewPoint(int page, ui::PointF point) const
{
    const ui::RectF rect = pageRect(page);
    return {rect.x + point.x * m_zoom, rect.y + point.y * m_zoom};
}

size_t PdfView::sharpTileCount() const
{
    const int64_t sharp = std::llround(m_renderScale * kScaleSteps);
    return size_t(std::count_if(m_tiles.begin(), m_tiles.end(), [sharp](const Tile& tile) { return tile.key.scale == sharp; }));
}

size_t PdfView::tilesAskedAt(double scale) const
{
    const auto found = m_tilesAsked.find(std::llround(scale * kScaleSteps));
    return found == m_tilesAsked.end() ? 0 : found->second;
}

bool PdfView::hasPendingTiles() const
{
    return std::any_of(m_pendingTiles.begin(), m_pendingTiles.end(),
                       [](const auto& entry) { return entry.second.request.isPending(); });
}

void PdfView::setPosition(ui::PointF position)
{
    setScrollPosition(position);
}

void PdfView::zoomTo(double target, ui::PointF at, bool animate)
{
    if (!m_document)
        return;
    target = std::clamp(target, minimumZoom(), maximumZoom());
    m_anchorPage = pagePoint(scrollPosition() + at, &m_anchorPoint);
    m_anchorView = at;
    m_fitted = std::abs(target - fitZoom()) < 0.0001;
    if (m_animation)
        m_animation->stop();
    m_anchored = true;
    if (animate && std::abs(target - m_zoom) > 0.0001 && window()) {
        if (!m_animation) {
            m_animation = std::make_unique<ui::Animation>(window());
            m_animation->setDuration(200ms);
            m_animation->setEasing(ui::Animation::Easing::OutCubic);
            m_animation->onUpdate = [this](double value) {
                setZoom(m_animationFrom + (m_animationTo - m_animationFrom) * value);
            };
        }
        m_animationFrom = m_zoom;
        m_animationTo = target;
        m_animation->start();
    } else {
        setZoom(target);
    }
}

// Steps compound on an animation's target, so quick wheel clicks add up.
void PdfView::zoomBy(double factor, ui::PointF at, bool animate)
{
    const double base = m_animation && m_animation->isRunning() ? m_animationTo : m_zoom;
    zoomTo(base * factor, at, animate);
}

void PdfView::setZoom(double zoom)
{
    m_zoom = zoom;
    m_canvas->requestLayout();
    // Laid out now, so the position below is clamped against the new content.
    ScrollView::layout();
    if (m_anchored && m_anchorPage >= 0) {
        setPosition({snap(pageLeft(m_anchorPage, m_zoom)) + m_anchorPoint.x * m_zoom - m_anchorView.x,
                     snap(pageTop(m_anchorPage, m_zoom)) + m_anchorPoint.y * m_zoom - m_anchorView.y});
    } else {
        setPosition(scrollPosition());
    }
    m_canvas->requestPaint();
    m_restTimer.start();
}

void PdfView::rest()
{
    if (!m_document)
        return;
    m_renderScale = m_zoom * ratio();
    updateTiles();
    m_canvas->requestPaint();
}

void PdfView::layout()
{
    const ui::SizeF size = geometry().size();
    if (size != m_lastSize) {
        m_lastSize = size;
        if (m_fitted) {
            m_zoom = fitZoom();
            m_canvas->requestLayout();
            m_restTimer.start();
        }
    }
    ScrollView::layout();
    if (!m_document || size.width <= 0)
        return;
    // The first pages at once; later changes once they come to rest.
    if (m_renderScale <= 0)
        rest();
    else if (std::abs(m_renderScale - m_zoom * ratio()) > 1e-9 && !m_restTimer.isActive())
        m_restTimer.start();
    updateCurrentPage();
}

void PdfView::positionChanged()
{
    if (!m_document)
        return;
    updateCurrentPage();
    updateTiles();
}

void PdfView::updateCurrentPage()
{
    if (!m_document || m_keepCurrentPage)
        return;
    const double top = scrollPosition().y + m_topInset;
    const double bottom = scrollPosition().y + geometry().height;
    int best = m_currentPage;
    double bestHeight = -1;
    for (int page = pageAt(top); page < m_document->pageCount(); ++page) {
        const double pageTopY = pageTop(page, m_zoom);
        if (pageTopY > bottom)
            break;
        const double shown = std::min(bottom, pageTopY + m_document->pageSizes()[size_t(page)].height * m_zoom)
                - std::max(top, pageTopY);
        if (shown > bestHeight + 0.5) {
            bestHeight = shown;
            best = page;
        }
    }
    if (best == m_currentPage)
        return;
    m_currentPage = best;
    if (onCurrentPageChanged)
        onCurrentPageChanged();
}

void PdfView::goToPage(int page)
{
    if (!m_document)
        return;
    page = std::clamp(page, 0, m_document->pageCount() - 1);
    m_keepCurrentPage = true;
    setPosition({scrollPosition().x, snap(pageTop(page, m_zoom)) - kMargin - m_topInset});
    m_keepCurrentPage = false;
    if (page != m_currentPage) {
        m_currentPage = page;
        if (onCurrentPageChanged)
            onCurrentPageChanged();
    }
}

void PdfView::goTo(int page, ui::PointF point)
{
    if (!m_document || page < 0 || page >= m_document->pageCount())
        return;
    const double x = snap(pageLeft(page, m_zoom)) + point.x * m_zoom;
    ui::PointF position = scrollPosition();
    if (x < position.x || x > position.x + geometry().width)
        position.x = x - kMargin;
    position.y = snap(pageTop(page, m_zoom)) + point.y * m_zoom - kMargin - m_topInset;
    setPosition(position);
}

void PdfView::scrollScreen(int direction)
{
    const ui::PointF position = scrollPosition();
    setPosition({position.x, position.y + direction * std::max(1.0, geometry().height - m_topInset - 40)});
}

void PdfView::setSelection(TextPosition anchor, TextPosition focus)
{
    if (anchor == m_anchor && focus == m_focus)
        return;
    m_anchor = anchor;
    m_focus = focus;
    m_canvas->requestPaint();
    if (onSelectionChanged)
        onSelectionChanged();
}

void PdfView::selectAll()
{
    if (m_document)
        setSelection({0, 0}, {m_document->pageCount() - 1, std::numeric_limits<size_t>::max()});
}

void PdfView::clearSelection()
{
    setSelection({}, {});
}

void PdfView::copy()
{
    if (!m_document || !hasSelection())
        return;
    m_document->readText(selectionStart(), selectionEnd(), [](std::string text) {
        if (!text.empty())
            ui::Clipboard::setText(text);
    });
}

void PdfView::setCurrentMatch(int page, int index)
{
    m_matchPage = page;
    m_matchIndex = index;
    m_canvas->requestPaint();
    scrollToMatch();
}

void PdfView::scrollToMatch()
{
    const std::vector<pdf::Match>* matches = m_document ? m_document->matches(m_matchPage) : nullptr;
    if (!matches || m_matchIndex < 0 || m_matchIndex >= int(matches->size()))
        return;
    const std::vector<base::RectF>& rects = (*matches)[size_t(m_matchIndex)].rects;
    if (rects.empty())
        return;
    ui::RectF points = toRect(rects.front());
    for (const base::RectF& rect : rects) {
        const ui::RectF other = toRect(rect);
        const double left = std::min(points.x, other.x);
        const double top = std::min(points.y, other.y);
        points = {left, top, std::max(points.right(), other.right()) - left, std::max(points.bottom(), other.bottom()) - top};
    }
    const ui::PointF pan = scrollPosition();
    const ui::PointF origin = viewPoint(m_matchPage, {points.x, points.y});
    const ui::RectF content {origin.x + pan.x, origin.y + pan.y, points.width * m_zoom, points.height * m_zoom};
    // Below the header, where it can be read.
    const ui::RectF shown {pan.x, pan.y + m_topInset, geometry().width, geometry().height - m_topInset};
    if (content.x >= shown.x && content.right() <= shown.right() && content.y >= shown.y
        && content.bottom() <= shown.bottom())
        return;
    // Into the middle, where the eye finds it.
    ui::PointF position = pan;
    if (content.x < shown.x || content.right() > shown.right())
        position.x = content.x + content.width / 2 - shown.width / 2;
    position.y = content.y + content.height / 2 - shown.height / 2 - m_topInset;
    setPosition(position);
}

const pdf::Link* PdfView::linkAt(ui::PointF content)
{
    ui::PointF point;
    const int page = pagePoint(content, &point);
    const std::vector<pdf::Link>* links = page >= 0 ? m_document->links(page, PdfWorker::Urgency::Now) : nullptr;
    if (!links)
        return nullptr;
    for (const pdf::Link& link : *links) {
        if (toRect(link.area).contains(point))
            return &link;
    }
    return nullptr;
}

void PdfView::followLink(const pdf::Link& link)
{
    if (!link.uri.empty()) {
        if (opensOutside(link.uri) && onOpenUri)
            onOpenUri(link.uri);
        return;
    }
    m_resolve = m_document->resolve(link.destination, [this](int page, ui::PointF point) { goTo(page, point); });
}

void PdfView::updateTiles()
{
    if (!m_document || m_renderScale <= 0 || geometry().width <= 0 || geometry().height <= 0)
        return;
    // While a zoom moves, what is there is drawn scaled; rest() asks anew.
    if (std::abs(m_renderScale - m_zoom * ratio()) > 1e-9)
        return;
    const double scale = m_renderScale;
    const int64_t scaleKey = std::llround(scale * kScaleSteps);
    const ui::PointF pan = scrollPosition();
    const ui::RectF shown {pan.x, pan.y, geometry().width, geometry().height};
    const double nearTop = shown.y - shown.height / 2;
    const double nearBottom = shown.bottom() + shown.height / 2;
    std::unordered_map<TileKey, PendingTile, TileHash> pending;
    int firstShown = -1;
    int lastShown = -1;
    for (int page = pageAt(std::max(0.0, nearTop)); page < m_document->pageCount(); ++page) {
        const ui::SizeF size = m_document->pageSizes()[size_t(page)];
        const double top = snap(pageTop(page, m_zoom));
        const double left = snap(pageLeft(page, m_zoom));
        const double bottom = top + size.height * m_zoom;
        if (top > nearBottom)
            break;
        if (bottom < nearTop)
            continue;
        const bool inSight = top < shown.bottom() && bottom > shown.y;
        if (inSight) {
            if (firstShown < 0)
                firstShown = page;
            lastShown = page;
            m_document->text(page);
            m_document->links(page);
        }
        const int pixelWidth = int(std::ceil(size.width * scale));
        const int pixelHeight = int(std::ceil(size.height * scale));
        // The part of the page wanted, in its pixels at the scale.
        const auto pixels = [&](double content, double origin, int limit) {
            return std::clamp((content - origin) / m_zoom * scale, 0.0, double(limit));
        };
        const int firstColumn = int(pixels(shown.x, left, pixelWidth)) / kTileSize;
        const int lastColumn = int(std::ceil(pixels(shown.right(), left, pixelWidth))) / kTileSize;
        const int firstRow = int(pixels(std::max(nearTop, top), top, pixelHeight)) / kTileSize;
        const int lastRow = int(std::ceil(pixels(std::min(nearBottom, bottom), top, pixelHeight))) / kTileSize;
        for (int row = firstRow; row <= lastRow && row * kTileSize < pixelHeight; ++row) {
            const double rowTop = top + row * kTileSize / scale * m_zoom;
            const double rowBottom = rowTop + kTileSize / scale * m_zoom;
            const bool rowInSight = rowTop < shown.bottom() && rowBottom > shown.y;
            for (int column = firstColumn; column <= lastColumn && column * kTileSize < pixelWidth; ++column) {
                const TileKey key {page, scaleKey, column, row};
                const auto kept = m_tileIndex.find(key);
                if (kept != m_tileIndex.end()) {
                    m_tiles.splice(m_tiles.begin(), m_tiles, kept->second);
                    continue;
                }
                const auto asked = m_pendingTiles.find(key);
                if (asked != m_pendingTiles.end() && asked->second.request.isPending()) {
                    asked->second.inSight = rowInSight;
                    pending.emplace(key, std::move(asked->second));
                    continue;
                }
                const base::Rect region(column * kTileSize, row * kTileSize,
                                        std::min(kTileSize, pixelWidth - column * kTileSize),
                                        std::min(kTileSize, pixelHeight - row * kTileSize));
                ++m_tilesAsked[scaleKey];
                pending.emplace(key, PendingTile {m_document->worker().run(
                                             rowInSight ? PdfWorker::Urgency::Visible : PdfWorker::Urgency::Near,
                                             [page, scale, region](const pdf::Document* document,
                                                                   const std::atomic<bool>* cancelled) {
                                                 pdf::Bitmap bitmap = document->render(page, scale, region, cancelled);
                                                 return ui::RasterImage(bitmap.width, bitmap.height,
                                                                        std::move(bitmap.pixels), true);
                                             },
                                             [this, key, scale](ui::RasterImage image) {
                                                 m_pendingTiles.erase(key);
                                                 if (!image.isNull())
                                                     tileArrived({key, scale, std::move(image)});
                                             }),
                                             rowInSight});
            }
        }
    }
    // What scrolled away is not drawn after all.
    m_pendingTiles = std::move(pending);
    dropOtherScales();
    if (firstShown >= 0)
        m_document->keepPageRequests(firstShown, lastShown);
}

void PdfView::tileArrived(Tile tile)
{
    m_tileBytes += tile.image.sizeInBytes();
    const TileKey key = tile.key;
    m_tiles.push_front(std::move(tile));
    m_tileIndex[key] = m_tiles.begin();
    dropOtherScales();
    while (m_tileBytes > kTileBytes && m_tiles.size() > 1) {
        m_tileBytes -= m_tiles.back().image.sizeInBytes();
        m_tileIndex.erase(m_tiles.back().key);
        m_tiles.pop_back();
    }
    m_canvas->requestPaint();
}

void PdfView::dropOtherScales()
{
    const bool waiting = std::any_of(m_pendingTiles.begin(), m_pendingTiles.end(), [](const auto& entry) {
        return entry.second.inSight && entry.second.request.isPending();
    });
    if (waiting)
        return;
    const int64_t sharp = std::llround(m_renderScale * kScaleSteps);
    for (auto it = m_tiles.begin(); it != m_tiles.end();) {
        if (it->key.scale == sharp) {
            ++it;
            continue;
        }
        m_tileBytes -= it->image.sizeInBytes();
        m_tileIndex.erase(it->key);
        it = m_tiles.erase(it);
    }
}

bool PdfView::scroll(const ui::ScrollEvent& event)
{
    if (event.stop && window() && window()->touchCenter())
        return ScrollView::scroll(event);
    if (!(event.modifiers & ui::ControlModifier)) {
        // A pan ends a running zoom, or its anchor would pull the view back.
        if (m_animation && m_animation->isRunning()) {
            m_animation->stop();
            setZoom(m_animationTo);
        }
        m_anchored = false;
        return ScrollView::scroll(event);
    }
    if (event.value120Y != 0)
        zoomBy(std::pow(1.25, -event.value120Y / 120.0), m_pointer, true);
    else if (event.deltaY != 0)
        zoomBy(std::pow(1.006, -event.deltaY), m_pointer, false);
    return true;
}

bool PdfView::gesture(const ui::GestureEvent& event)
{
    if (event.type == ui::GestureEvent::Type::PinchBegin) {
        m_pinchScale = 1;
        if (window() && window()->touchCenter())
            zoomTo(m_zoom, mapFromWindow(*window()->touchCenter()), false);
        return true;
    }
    if (event.type == ui::GestureEvent::Type::PinchUpdate) {
        const double delta = event.scale / m_pinchScale;
        m_pinchScale = event.scale;
        if (window() && window()->touchCenter()) {
            m_anchorView = mapFromWindow(*window()->touchCenter());
            const double target = std::clamp(m_zoom * delta, minimumZoom(), maximumZoom());
            m_fitted = std::abs(target - fitZoom()) < 0.0001;
            setZoom(target);
        } else {
            zoomTo(m_zoom * delta, m_pointer, false);
        }
        return true;
    }
    return event.type == ui::GestureEvent::Type::PinchEnd;
}

void PdfView::hoverMove(const ui::PointerEvent& event)
{
    m_pointer = event.position;
    if (m_document)
        m_canvas->updateCursor(scrollPosition() + event.position);
}

void PdfView::setAnnotations(PdfAnnotations* annotations)
{
    m_annotations = annotations;
    m_selectedAnnotation = 0;
    if (annotations) {
        m_annotationsSubscription = annotations->changed.connect([this] {
            if (m_selectedAnnotation != 0 && !m_annotations->find(m_selectedAnnotation)) {
                m_selectedAnnotation = 0;
                if (onSelectedAnnotationChanged)
                    onSelectedAnnotationChanged();
            }
            m_canvas->requestPaint();
        });
    } else {
        m_annotationsSubscription = {};
    }
    m_canvas->requestPaint();
}

void PdfView::setTool(AnnotationTool tool)
{
    if (m_tool == tool)
        return;
    m_tool = tool;
    if (tool != AnnotationTool::Select)
        selectAnnotation(0);
    if (m_document)
        m_canvas->updateCursor(scrollPosition() + m_pointer);
    if (onToolChanged)
        onToolChanged();
}

void PdfView::setStrokeColor(ui::Color color)
{
    m_strokeColor = color;
}

void PdfView::setStrokeWidth(double width)
{
    m_strokeWidth = std::clamp(width, 0.5, 24.0);
}

void PdfView::selectAnnotation(uint64_t id)
{
    if (m_selectedAnnotation == id)
        return;
    m_selectedAnnotation = id;
    m_canvas->requestPaint();
    if (onSelectedAnnotationChanged)
        onSelectedAnnotationChanged();
}

void PdfView::deleteSelectedAnnotation()
{
    if (!m_annotations || m_selectedAnnotation == 0)
        return;
    const uint64_t id = m_selectedAnnotation;
    m_selectedAnnotation = 0;
    m_annotations->remove(id);
    if (onSelectedAnnotationChanged)
        onSelectedAnnotationChanged();
}

bool PdfView::addSignature(const std::string& pngPath)
{
    if (!m_document || !m_annotations)
        return false;
    ui::Image img = ui::Image::fromFile(pngPath);
    if (img.isNull())
        return false;
    const int page = std::clamp(m_currentPage, 0, m_document->pageCount() - 1);
    const ui::SizeF pageSize = m_document->pageSizes()[size_t(page)];
    const double targetW = std::min(180.0, pageSize.width * 0.5);
    const double aspect = double(img.height()) / std::max(1, img.width());
    const double targetH = std::min(targetW * aspect, pageSize.height * 0.4);
    const double finalW = targetH / aspect;

    // Place near the center of the visible part of `page`, or page center.
    const ui::RectF pr = pageRect(page);
    const double visTop = std::max(pr.y, m_topInset);
    const double visBottom = std::min(pr.bottom(), geometry().height);
    const double centerY = visBottom > visTop ? ((visTop + visBottom) * 0.5 - pr.y) / m_zoom : pageSize.height * 0.5;
    const double centerX = pageSize.width * 0.5;

    SignatureAnnotation sig;
    sig.pngPath = pngPath;
    sig.image = std::move(img);
    std::vector<uint32_t> pixels(sig.image.bits(),
                                 sig.image.bits() + size_t(sig.image.width()) * size_t(sig.image.height()));
    sig.raster = ui::RasterImage(sig.image.width(), sig.image.height(), std::move(pixels), false);
    sig.rect = {std::clamp(centerX - finalW * 0.5, 0.0, std::max(0.0, pageSize.width - finalW)),
                std::clamp(centerY - targetH * 0.5, 0.0, std::max(0.0, pageSize.height - targetH)), finalW, targetH};

    const uint64_t id = m_annotations->add(page, std::move(sig));
    setTool(AnnotationTool::Select);
    selectAnnotation(id);
    return true;
}

void PdfView::highlightSelection()
{
    if (!m_document || !m_annotations || !hasSelection())
        return;
    const TextPosition start = selectionStart();
    const TextPosition end = selectionEnd();
    m_annotations->beginBatch();
    for (int page = start.page; page <= end.page; ++page) {
        if (const pdf::PageText* text = m_document->text(page, PdfWorker::Urgency::Now)) {
            const size_t first = page == start.page ? start.index : 0;
            const size_t last = page == end.page ? end.index : text->characters.size();
            std::vector<ui::RectF> rects = rangeRects(*text, first, last);
            if (!rects.empty()) {
                HighlightAnnotation hl;
                hl.rects = std::move(rects);
                hl.color = m_strokeColor.withAlpha(0.35);
                m_annotations->add(page, std::move(hl));
            }
        }
    }
    m_annotations->endBatch();
    clearSelection();
}
