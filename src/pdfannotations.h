// SPDX-FileCopyrightText: 2026 Reion Wong <reionwong@gmail.com>
// SPDX-License-Identifier: BSD-3-Clause

#pragma once

#include "base/signal.h"
#include "ui/geometry.h"
#include "ui/image.h"
#include "ui/raster_image.h"

#include <cstdint>
#include <memory>
#include <string>
#include <variant>
#include <vector>

// Annotation tool modes for PDF markup.
enum class AnnotationTool {
    Select,
    Draw,
    Highlight,
    Eraser,
    Text,
    Rectangle,
    Ellipse,
    Triangle,
    Arrow,
};

struct InkAnnotation
{
    std::vector<cutefish::ui::PointF> points;
    cutefish::ui::Color color {28, 28, 30, 255};
    double strokeWidth = 3.0;
};

struct HighlightAnnotation
{
    std::vector<cutefish::ui::RectF> rects;
    cutefish::ui::Color color {255, 204, 0, 96};
};

struct TextAnnotation
{
    enum class BackgroundStyle {
        None,
        Solid,
        Rounded,
        Bordered,
    };

    enum class ListStyle {
        None,
        Bullet,
        Decimal,
        LowerAlpha,
        LowerRoman,
    };

    cutefish::ui::RectF rect;
    std::string text;
    cutefish::ui::Color color {28, 28, 30, 255};
    double fontSize = 14.0;
    bool bold = false;
    BackgroundStyle backgroundStyle = BackgroundStyle::None;
    cutefish::ui::Color backgroundColor {255, 255, 255, 255};
    cutefish::ui::Color borderColor {0, 0, 0, 0};
    ListStyle listStyle = ListStyle::None;
};

std::string formatListPrefix(TextAnnotation::ListStyle style, int index);
std::string_view matchListPrefix(std::string_view line, TextAnnotation::ListStyle preferredStyle,
                                 TextAnnotation::ListStyle* outStyle = nullptr, int* outIndex = nullptr);
std::string applyListStyleToText(const std::string& text, TextAnnotation::ListStyle style);

struct ShapeAnnotation
{
    enum class Kind {
        Rectangle,
        Ellipse,
        Triangle,
        Arrow,
    };
    Kind kind = Kind::Rectangle;
    cutefish::ui::PointF start;
    cutefish::ui::PointF end;
    cutefish::ui::Color color {255, 59, 48, 255};
    double strokeWidth = 2.5;
    bool filled = false;
};

struct SignatureAnnotation
{
    cutefish::ui::RectF rect;
    std::string pngPath;
    cutefish::ui::Image image;
    cutefish::ui::RasterImage raster;
};

using AnnotationPayload = std::variant<InkAnnotation, HighlightAnnotation, TextAnnotation, ShapeAnnotation, SignatureAnnotation>;

struct PdfAnnotation
{
    uint64_t id = 0;
    int page = 0;
    AnnotationPayload payload;

    cutefish::ui::RectF bounds() const;
    bool hitTest(cutefish::ui::PointF point, double tolerance = 6.0) const;
    bool intersectsSegment(cutefish::ui::PointF a, cutefish::ui::PointF b, double tolerance = 6.0) const;
    void translate(cutefish::ui::PointF delta);
    void setBounds(const cutefish::ui::RectF& rect);
    bool isResizable() const;
    bool preservesAspectRatio() const;
};

// Stores all annotations on a PDF document with undo/redo history and dirty tracking.
class PdfAnnotations
{
public:
    PdfAnnotations() = default;

    uint64_t add(int page, AnnotationPayload payload);
    bool remove(uint64_t id);
    // Removes all annotations on `page` intersecting the segment [a, b] in one undo step.
    bool eraseAlong(int page, cutefish::ui::PointF a, cutefish::ui::PointF b, double tolerance = 6.0);
    // Groups multiple eraseAlong calls (e.g. a single drag) into one undo step.
    void beginBatch();
    void endBatch();

    bool updateBounds(uint64_t id, const cutefish::ui::RectF& before, const cutefish::ui::RectF& after);
    bool updateText(uint64_t id, const std::string& text);
    bool updatePayload(uint64_t id, AnnotationPayload after);
    void setBoundsDirect(uint64_t id, const cutefish::ui::RectF& rect);

    const PdfAnnotation* find(uint64_t id) const;
    PdfAnnotation* find(uint64_t id);
    std::vector<const PdfAnnotation*> forPage(int page) const;
    const std::vector<PdfAnnotation>& all() const { return m_items; }
    bool isEmpty() const { return m_items.empty(); }

    // Topmost annotation at `point` on `page`, or nullptr.
    const PdfAnnotation* hitTest(int page, cutefish::ui::PointF point, double tolerance = 6.0) const;

    bool canUndo() const { return !m_undo.empty(); }
    bool canRedo() const { return !m_redo.empty(); }
    void undo();
    void redo();

    bool isDirty() const { return m_revision != m_savedRevision; }
    void markSaved();
    void clear();

    cutefish::base::Signal<> changed;

private:
    struct Command
    {
        enum class Type {
            Add,
            Remove,
            MoveResize,
            EditText,
            EditPayload,
            Batch,
        };
        Type type = Type::Add;
        PdfAnnotation item;
        size_t index = 0;
        cutefish::ui::RectF rectBefore;
        cutefish::ui::RectF rectAfter;
        std::string textBefore;
        std::string textAfter;
        AnnotationPayload payloadBefore;
        AnnotationPayload payloadAfter;
        std::vector<Command> children;
    };

    void pushCommand(Command cmd);
    void apply(const Command& cmd, bool undo);

    std::vector<PdfAnnotation> m_items;
    std::vector<Command> m_undo;
    std::vector<Command> m_redo;
    uint64_t m_nextId = 1;
    uint64_t m_revision = 0;
    uint64_t m_savedRevision = 0;
    int m_batchDepth = 0;
    std::vector<Command> m_batchCommands;
};
