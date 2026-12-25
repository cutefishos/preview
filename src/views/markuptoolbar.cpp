// SPDX-FileCopyrightText: 2026 Reion Wong <reionwong@gmail.com>
// SPDX-License-Identifier: BSD-3-Clause

#include "markuptoolbar.h"

#include "base/i18n.h"
#include "ui/cell_layout.h"
#include "ui/color_provider.h"
#include "ui/event.h"
#include "ui/header_button.h"
#include "ui/painter.h"
#include "ui/theme.h"
#include "ui/window.h"

#include <algorithm>
#include <cmath>
#include <utility>

using namespace cutefish;
using cutefish::i18n::tr;
using ui::rounding::centeredStart;

static constexpr double kButtonSize = 28;
static constexpr double kButtonGap = 4;
static constexpr double kDividerGap = 10;
static constexpr double kColorSize = 18;

MarkupToolbar::MarkupToolbar()
{
    m_tools.push_back({AnnotationTool::Select, addToolButton(AnnotationTool::Select, "select-cursor")});
    m_tools.push_back({AnnotationTool::Draw, addToolButton(AnnotationTool::Draw, "draw")});
    m_tools.push_back({AnnotationTool::Highlight, addToolButton(AnnotationTool::Highlight, "highlight")});
    m_tools.push_back({AnnotationTool::Eraser, addToolButton(AnnotationTool::Eraser, "eraser")});

    m_tools.push_back({AnnotationTool::Rectangle, addToolButton(AnnotationTool::Rectangle, "shape-rect")});
    m_tools.push_back({AnnotationTool::Arrow, addToolButton(AnnotationTool::Arrow, "shape-arrow")});
    m_tools.push_back({AnnotationTool::Text, addToolButton(AnnotationTool::Text, "text-note")});

    m_signature = addChild<ui::HeaderButton>(std::string(), kButtonSize);
    m_signature->setGlyph("signature", 16);
    m_signature->onClicked = [this] {
        if (onSignatureClicked)
            onSignatureClicked();
    };

    m_widthButton = addChild<ui::HeaderButton>(std::string(), kButtonSize);
    m_widthButton->setGlyph("line-width", 16);
    m_widthButton->onClicked = [this] { openWidthMenu(); };

    m_undo = addChild<ui::HeaderButton>(std::string(), kButtonSize);
    m_undo->setGlyph("undo", 16);
    m_undo->setEnabled(false);
    m_undo->onClicked = [this] {
        if (onUndo)
            onUndo();
    };

    m_redo = addChild<ui::HeaderButton>(std::string(), kButtonSize);
    m_redo->setGlyph("redo", 16);
    m_redo->setEnabled(false);
    m_redo->onClicked = [this] {
        if (onRedo)
            onRedo();
    };

    updateSelection();
}

ui::HeaderButton* MarkupToolbar::addToolButton(AnnotationTool tool, const char* glyph)
{
    ui::HeaderButton* button = addChild<ui::HeaderButton>(std::string(), kButtonSize);
    button->setGlyph(glyph, 16);
    button->onClicked = [this, tool] {
        setTool(tool);
        if (onToolSelected)
            onToolSelected(tool);
    };
    return button;
}

void MarkupToolbar::setTool(AnnotationTool tool)
{
    if (m_tool == tool)
        return;
    m_tool = tool;
    updateSelection();
}

void MarkupToolbar::setColor(ui::Color color)
{
    m_color = color;
    requestPaint();
}

void MarkupToolbar::setStrokeWidth(double width)
{
    m_strokeWidth = width;
    requestPaint();
}

void MarkupToolbar::setUndoRedoEnabled(bool canUndo, bool canRedo)
{
    m_undo->setEnabled(canUndo);
    m_redo->setEnabled(canRedo);
}

void MarkupToolbar::retranslate()
{
}

void MarkupToolbar::updateSelection()
{
    const ui::Color accent = ui::color(ui::ColorId::Highlight);
    for (const ToolButton& tb : m_tools) {
        const bool active = tb.tool == m_tool;
        tb.button->setChecked(active);
        tb.button->setGlyphColor(active ? std::optional<ui::Color>(accent) : std::nullopt);
    }
    requestPaint();
}

void MarkupToolbar::openWidthMenu()
{
    if (!window())
        return;
    m_popup = std::make_unique<ui::Menu>();
    const std::pair<const char*, double> options[] = {
            {"Thin (2 pt)", 2.0},
            {"Medium (4 pt)", 4.0},
            {"Thick (7 pt)", 7.0},
    };
    for (const auto& [label, width] : options) {
        const size_t row = m_popup->addItem(tr(label), [this, w = width] {
            setStrokeWidth(w);
            if (onStrokeWidthSelected)
                onStrokeWidthSelected(w);
        });
        m_popup->setItemChecked(row, std::abs(m_strokeWidth - width) < 1.1);
    }
    const ui::RectF g = m_widthButton->geometry();
    m_popup->popup(window(), m_widthButton->mapToWindow({0, g.height}));
}

void MarkupToolbar::openColorMenu()
{
    if (!window())
        return;
    m_popup = std::make_unique<ui::Menu>();
    const std::pair<const char*, ui::Color> colors[] = {
            {"Black", {28, 28, 30, 255}},
            {"Red", {255, 59, 48, 255}},
            {"Blue", {0, 122, 255, 255}},
            {"Green", {52, 199, 89, 255}},
            {"Orange", {255, 149, 0, 255}},
            {"Yellow", {255, 204, 0, 255}},
            {"Purple", {175, 82, 222, 255}},
    };
    for (const auto& [label, c] : colors) {
        const size_t row = m_popup->addItem(tr(label), [this, col = c] {
            setColor(col);
            if (onColorSelected)
                onColorSelected(col);
        });
        m_popup->setItemChecked(row, c.r == m_color.r && c.g == m_color.g && c.b == m_color.b);
    }
    m_popup->popup(window(), mapToWindow({m_colorRect.x, m_colorRect.bottom() + 4}));
}

void MarkupToolbar::layout()
{
    const double h = geometry().height;
    const double y = centeredStart(h, kButtonSize);

    // Group 1: 4 tools | Group 2: 3 tools + signature | Group 3: width + color | Group 4: undo + redo
    const double group1W = 4 * kButtonSize + 3 * kButtonGap;
    const double group2W = 4 * kButtonSize + 3 * kButtonGap;
    const double group3W = kButtonSize + kButtonGap + kButtonSize;
    const double group4W = 2 * kButtonSize + kButtonGap;
    const double totalW = group1W + group2W + group3W + group4W + 3 * (2 * kDividerGap + 1);

    double x = std::max(8.0, centeredStart(geometry().width, totalW));
    m_dividers.clear();

    // Group 1: Select, Draw, Highlight, Eraser
    for (size_t i = 0; i < 4; ++i) {
        m_tools[i].button->setGeometry({x, y, kButtonSize, kButtonSize});
        x += kButtonSize + kButtonGap;
    }
    x -= kButtonGap;
    m_dividers.push_back(x + kDividerGap);
    x += 2 * kDividerGap + 1;

    // Group 2: Rect, Arrow, Text, Signature
    for (size_t i = 4; i < m_tools.size(); ++i) {
        m_tools[i].button->setGeometry({x, y, kButtonSize, kButtonSize});
        x += kButtonSize + kButtonGap;
    }
    m_signature->setGeometry({x, y, kButtonSize, kButtonSize});
    x += kButtonSize;
    m_dividers.push_back(x + kDividerGap);
    x += 2 * kDividerGap + 1;

    // Group 3: Stroke Width, Color Swatch
    m_widthButton->setGeometry({x, y, kButtonSize, kButtonSize});
    x += kButtonSize + kButtonGap;
    m_colorRect = {x + (kButtonSize - kColorSize) * 0.5, centeredStart(h, kColorSize), kColorSize, kColorSize};
    x += kButtonSize;
    m_dividers.push_back(x + kDividerGap);
    x += 2 * kDividerGap + 1;

    // Group 4: Undo, Redo
    m_undo->setGeometry({x, y, kButtonSize, kButtonSize});
    x += kButtonSize + kButtonGap;
    m_redo->setGeometry({x, y, kButtonSize, kButtonSize});
}

void MarkupToolbar::paint(ui::Painter& painter)
{
    const ui::RectF rect = localRect();
    const ui::Theme& theme = ui::Theme::current();
    const double line = 1 / painter.scale();
    const ui::Color sep = ui::color(ui::ColorId::HeaderSeparator);
    // Subtle hairline separating the top bar from the markup strip;
    // the frosted glass material and bottom hairline come from HeaderBackdrop.
    painter.drawHorizontalLine(0, 0, rect.width, sep.withAlpha(sep.a / 255.0 * 0.45));
    (void)line;

    for (const double dx : m_dividers)
        painter.drawVerticalLine(dx, 9, rect.height - 18, sep);

    // Active stroke color swatch in a rounded frame (macOS Markup style).
    painter.strokeRoundedRect(m_colorRect, 4, theme.text.withAlpha(0.28), 1);
    painter.fillRoundedRect(m_colorRect.adjusted(3, 3, -3, -3), 2, m_color);
}

void MarkupToolbar::pointerPress(const ui::PointerEvent& event)
{
    if (event.button != ui::MouseButton::Left)
        return;
    if (m_colorRect.adjusted(-4, -4, 4, 4).contains(event.position))
        openColorMenu();
}
