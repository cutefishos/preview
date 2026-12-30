// SPDX-FileCopyrightText: 2026 Reion Wong <reionwong@gmail.com>
// SPDX-License-Identifier: BSD-3-Clause

#include "markuptoolbar.h"

#include "base/i18n.h"
#include "ui/animation.h"
#include "ui/application.h"
#include "ui/cell_layout.h"
#include "ui/color_provider.h"
#include "ui/dialog_window.h"
#include "ui/event.h"
#include "ui/header_button_group.h"
#include "ui/icon.h"
#include "ui/keys.h"
#include "ui/label.h"
#include "ui/layout.h"
#include "ui/painter.h"
#include "ui/path.h"
#include "ui/text_field.h"
#include "ui/text_layout.h"
#include "ui/theme.h"
#include "ui/window.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <sstream>
#include <utility>

using namespace cutefish;
using cutefish::i18n::tr;
using ui::rounding::centeredStart;

namespace {

struct NamedColor
{
    const char* name;
    ui::Color color;
};

constexpr std::array<NamedColor, 8> kMarkupColors = {{
        {"Black", {28, 28, 30, 255}},
        {"White", {255, 255, 255, 255}},
        {"Red", {255, 59, 48, 255}},
        {"Blue", {0, 122, 255, 255}},
        {"Green", {52, 199, 89, 255}},
        {"Orange", {255, 149, 0, 255}},
        {"Yellow", {255, 204, 0, 255}},
        {"Purple", {175, 82, 222, 255}},
}};

std::string formatSizeNumber(double size)
{
    std::ostringstream ss;
    if (std::abs(size - std::round(size)) < 0.05)
        ss << long(std::round(size));
    else
        ss.setf(std::ios::fixed), ss.precision(1), ss << size;
    return ss.str();
}

bool sameColor(ui::Color a, ui::Color b)
{
    return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}

class CustomFontSizeContent : public ui::ColumnLayout
{
public:
    CustomFontSizeContent(double initialSize, std::function<void(double)> onAccept, std::function<void()> onCancel)
        : m_onAccept(std::move(onAccept))
        , m_onCancel(std::move(onCancel))
    {
        setSpacing(12);
        setPadding({0, 16, 0, 0});

        auto* label = addChild<ui::Label>(tr("Font size (6–200 pt):"));
        label->setWrap(true);
        label->setColor(ui::ColorId::DisabledText);
        label->setLayoutHints({.fillWidth = true});

        m_field = addChild<ui::TextField>();
        m_field->setName("customFontSizeField");
        m_field->setText(formatSizeNumber(initialSize));
        m_field->setValidator([](const std::string& text) {
            int dots = 0;
            for (const char c : text) {
                if (c == '.') {
                    if (++dots > 1)
                        return false;
                } else if (c < '0' || c > '9') {
                    return false;
                }
            }
            return true;
        });
        m_field->setLayoutHints({.fillWidth = true});
        m_field->onAccepted = [this] { accept(); };
        m_field->onTextChanged = [this] { m_apply->setEnabled(parsedSize().has_value()); };

        auto* actions = addChild<ui::RowLayout>();
        actions->setSpacing(8);
        ui::LayoutHints actionHints {.horizontalAlignment = ui::Alignment::End};
        actionHints.margins.top = 4;
        actions->setLayoutHints(actionHints);

        auto* cancel = actions->addChild<ui::DialogButton>(tr("Cancel"));
        cancel->onClicked = [this] {
            if (m_onCancel)
                m_onCancel();
        };
        m_apply = actions->addChild<ui::DialogButton>(tr("Apply"), true);
        m_apply->onClicked = [this] { accept(); };
        m_apply->setEnabled(parsedSize().has_value());
    }

    ui::TextField* field() const { return m_field; }

private:
    std::optional<double> parsedSize() const
    {
        const std::string& t = m_field->text();
        if (t.empty() || t == ".")
            return std::nullopt;
        try {
            const double val = std::stod(t);
            if (!std::isfinite(val) || val <= 0.0)
                return std::nullopt;
            return std::clamp(val, 6.0, 200.0);
        } catch (...) {
            return std::nullopt;
        }
    }

    void accept()
    {
        if (const auto val = parsedSize()) {
            if (m_onAccept)
                m_onAccept(*val);
        }
    }

    ui::TextField* m_field = nullptr;
    ui::DialogButton* m_apply = nullptr;
    std::function<void(double)> m_onAccept;
    std::function<void()> m_onCancel;
};

} // namespace

// Unified toolbar button for icons, color swatch, and font-size selector:
// uses native Cutefish header tokens, focus rings, smooth hover transitions,
// and consistent selected/unselected/disabled states.
class MarkupToolbar::ToolbarButton : public ui::View
{
public:
    enum class Kind {
        Glyph,
        Swatch,
        TextLabel,
    };

    ToolbarButton() = default;

    void setGlyph(std::string name, double iconSize = 16)
    {
        m_kind = Kind::Glyph;
        m_glyphSize = iconSize;
        if (!m_icon)
            m_icon = addChild<ui::Icon>(std::move(name), iconSize);
        else
            m_icon->setIconName(std::move(name));
        m_icon->setSize(iconSize);
        m_icon->setVisible(true);
        requestLayout();
        requestPaint();
    }

    void setSwatchColor(ui::Color color)
    {
        m_kind = Kind::Swatch;
        if (m_icon)
            m_icon->setVisible(false);
        m_swatchColor = color;
        requestPaint();
    }

    void setTextLabel(std::string text)
    {
        m_kind = Kind::TextLabel;
        if (m_icon)
            m_icon->setVisible(false);
        m_text = std::move(text);
        requestPaint();
    }

    void setBadgeColor(std::optional<ui::Color> color)
    {
        m_badgeColor = color;
        requestPaint();
    }

    void setHasMenu(bool hasMenu)
    {
        if (m_hasMenu == hasMenu)
            return;
        m_hasMenu = hasMenu;
        requestLayout();
        requestPaint();
    }

    void setChecked(bool checked)
    {
        if (m_checked == checked)
            return;
        m_checked = checked;
        requestLayout();
        requestPaint();
    }

    bool isChecked() const { return m_checked; }

    void setMenuOpen(bool open)
    {
        if (m_menuOpen == open)
            return;
        m_menuOpen = open;
        requestLayout();
        requestPaint();
    }

    ui::RectF visualRect() const override
    {
        return hasVisibleFocus() ? localRect().adjusted(-2, -2, 2, 2) : localRect();
    }

    bool acceptsPointer() const override { return true; }
    bool acceptsFocus() const override { return isEnabled(); }
    std::function<void()> onClicked;

protected:
    void layout() override
    {
        if (!m_icon)
            return;
        const ui::RectF bounds = localRect();
        const double glyphSize = bounds.height < 25.0 ? 14.0 : m_glyphSize;
        m_icon->setSize(glyphSize);
        const double iconCenterW = m_hasMenu ? std::max(glyphSize, bounds.width - 6.0) : bounds.width;
        m_icon->setGeometry({std::round((iconCenterW - glyphSize) * 0.5),
                             std::round((bounds.height - glyphSize) * 0.5), glyphSize, glyphSize});
        const ui::Theme& theme = ui::Theme::current();
        const ui::Window* win = window();
        const bool dark = win ? win->headerDarkMode() : theme.darkMode;
        const ui::Color headerInk = ui::ColorProvider::forMode(dark).get(ui::ColorId::HeaderButtonTint);
        const ui::Color ink = m_checked ? ui::color(ui::ColorId::HighlightedText) : headerInk;
        m_icon->setColor(ink);
        const double baseOpacity = !isEnabled() ? 0.42
                                 : (m_checked || m_menuOpen || m_hovered) ? 1.0
                                 : (win && win->isActive()) ? 0.88
                                                            : 0.62;
        m_icon->setOpacity(baseOpacity);
    }

    void pointerEnter() override
    {
        m_hovered = true;
        animateHover(1.0);
        requestLayout();
    }

    void pointerLeave() override
    {
        m_hovered = false;
        animateHover(0.0);
        requestLayout();
    }

    void pointerPress(const ui::PointerEvent& event) override
    {
        if (!isEnabled() || event.button != ui::MouseButton::Left)
            return;
        m_pressed = true;
        requestPaint();
    }

    void pointerRelease(const ui::PointerEvent& event) override
    {
        if (!m_pressed)
            return;
        m_pressed = false;
        requestPaint();
        if (isEnabled() && localRect().contains(event.position) && onClicked)
            onClicked();
    }

    bool keyPress(const ui::KeyEvent& event) override
    {
        if (!isEnabled() || event.modifiers != ui::NoModifier)
            return false;
        if (event.key == ui::key::Space) {
            m_pressed = true;
            requestPaint();
            return true;
        }
        if (event.key == ui::key::Return || event.key == ui::key::KeypadEnter) {
            if (onClicked)
                onClicked();
            return true;
        }
        return false;
    }

    bool keyRelease(const ui::KeyEvent& event) override
    {
        if (event.key != ui::key::Space || !m_pressed)
            return false;
        m_pressed = false;
        requestPaint();
        if (isEnabled() && onClicked)
            onClicked();
        return true;
    }

    void focusIn(ui::FocusReason) override { requestPaint(); }
    void focusOut() override
    {
        m_pressed = false;
        requestPaint();
    }

    void enabledChanged() override
    {
        if (!isEnabled()) {
            m_hovered = false;
            m_pressed = false;
            m_hoverProgress = 0.0;
        }
        requestLayout();
        requestPaint();
    }

    void paint(ui::Painter& painter) override
    {
        const ui::Theme& theme = ui::Theme::current();
        const ui::Window* win = window();
        const bool dark = win ? win->headerDarkMode() : theme.darkMode;
        const auto& colors = ui::ColorProvider::forMode(dark);
        const ui::Color headerInk = colors.get(ui::ColorId::HeaderButtonTint);
        const ui::Color hoverColor = colors.get(ui::ColorId::RoundButtonHovered);
        const ui::Color openColor = colors.get(ui::ColorId::RowComboBoxOpen);
        const ui::Color accent = ui::color(ui::ColorId::Highlight);
        const ui::Color onAccent = ui::color(ui::ColorId::HighlightedText);
        const ui::RectF bounds = localRect();
        const double radius = std::max(4.0, theme.smallRadius - 2.0);

        if (hasVisibleFocus()) {
            painter.drawRoundedRect(bounds.adjusted(-2, -2, 2, 2), {radius, -2, ui::Corners::Circular},
                                    ui::Color {0, 0, 0, 0}, 2.0, ui::color(ui::ColorId::ButtonFocusRing));
        }

        if (isEnabled()) {
            if (m_checked) {
                const ui::Color fill = m_pressed ? accent.withAlpha(0.84) : accent;
                painter.drawRoundedRect(bounds, {radius, 0, ui::Corners::Circular}, fill);
            } else if (m_pressed) {
                painter.drawRoundedRect(bounds, {radius, 0, ui::Corners::Circular},
                                        headerInk.withAlpha(dark ? 0.18 : 0.16));
            } else if (m_menuOpen) {
                painter.drawRoundedRect(bounds, {radius, 0, ui::Corners::Circular}, openColor,
                                        1.0 / painter.scale(), headerInk.withAlpha(dark ? 0.18 : 0.14));
            } else if (m_hoverProgress > 0.01) {
                painter.drawRoundedRect(bounds, {radius, 0, ui::Corners::Circular},
                                        hoverColor.withAlpha((hoverColor.a / 255.0) * m_hoverProgress));
            }
        }

        const ui::Color ink = m_checked ? onAccent : headerInk;
        const double inkAlpha = !isEnabled() ? 0.42
                              : (m_checked || m_menuOpen || m_hovered) ? 1.0
                              : (win && win->isActive()) ? 0.88
                                                         : 0.62;

        if (m_kind == Kind::Glyph) {
            if (m_hasMenu) {
                ui::Path chev;
                const double cx = bounds.right() - 4.75;
                const double cy = bounds.height * 0.5 + 0.5;
                chev.moveTo(cx - 1.75, cy - 0.85);
                chev.lineTo(cx, cy + 1.0);
                chev.lineTo(cx + 1.75, cy - 0.85);
                painter.strokePath(chev, ink.withAlpha(inkAlpha * (m_checked ? 0.92 : 0.72)), 1.1,
                                   ui::LineCap::Round, ui::LineJoin::Round);
            }
            if (m_badgeColor && m_badgeColor->a > 0) {
                const ui::RectF dot {bounds.right() - 6.0, bounds.y + 2.5, 4.5, 4.5};
                painter.fillEllipse(dot, *m_badgeColor);
                painter.strokeRoundedRect(dot, 2.25, headerInk.withAlpha(0.35), 1);
            }
        } else if (m_kind == Kind::Swatch) {
            const double kSwatch = bounds.height < 25.0 ? 11.0 : 13.0;
            const ui::RectF dot {(bounds.width - kSwatch) * 0.5, (bounds.height - kSwatch) * 0.5, kSwatch, kSwatch};
            painter.fillEllipse(dot, m_swatchColor);
            painter.strokeRoundedRect(dot, kSwatch * 0.5, headerInk.withAlpha(0.3), 1);
        } else if (m_kind == Kind::TextLabel) {
            const double fontPt = bounds.height < 25.0 ? theme.smallFontSize() : theme.smallFontSize() + 1.5;
            ui::TextLayout layout(m_text, ui::FontSpec {"sans-serif", fontPt}, painter.scale(), true);
            layout.setDefaultColor(ink.withAlpha(inkAlpha));
            layout.beginLayout();
            const int idx = layout.createLine(std::max(10.0, bounds.width - 8.0), {0, 0});
            layout.endLayout();
            if (idx >= 0) {
                const auto& line = layout.lineAt(idx);
                const double chevW = m_hasMenu ? 7.0 : 0.0;
                const double totalW = line.naturalTextWidth + chevW;
                const double tx = (bounds.width - totalW) * 0.5;
                const double ty = (bounds.height - (line.ascent + line.descent)) * 0.5;
                layout.draw(painter, {tx, ty});
                if (m_hasMenu) {
                    ui::Path chev;
                    const double cx = tx + line.naturalTextWidth + 4.5;
                    const double cy = bounds.height * 0.5 + 0.5;
                    chev.moveTo(cx - 1.75, cy - 0.85);
                    chev.lineTo(cx, cy + 1.0);
                    chev.lineTo(cx + 1.75, cy - 0.85);
                    painter.strokePath(chev, ink.withAlpha(inkAlpha * 0.78), 1.1, ui::LineCap::Round,
                                       ui::LineJoin::Round);
                }
            }
        }
    }

private:
    void animateHover(double target)
    {
        if (ui::Application::instance()->platform() == ui::Application::Platform::Headless || !window()) {
            if (m_hoverAnim)
                m_hoverAnim->stop();
            m_hoverProgress = target;
            requestPaint();
            return;
        }
        if (!m_hoverAnim) {
            m_hoverAnim = std::make_unique<ui::Animation>(window());
            m_hoverAnim->setDuration(std::chrono::milliseconds(110));
            m_hoverAnim->setEasing(ui::Animation::Easing::OutCubic);
            m_hoverAnim->onUpdate = [this](double value) {
                m_hoverProgress = m_hoverFrom + (m_hoverTo - m_hoverFrom) * value;
                requestPaint();
            };
        }
        m_hoverAnim->stop();
        m_hoverFrom = m_hoverProgress;
        m_hoverTo = target;
        m_hoverAnim->start();
    }

    Kind m_kind = Kind::Glyph;
    ui::Icon* m_icon = nullptr;
    double m_glyphSize = 16.0;
    ui::Color m_swatchColor {255, 59, 48, 255};
    std::string m_text;
    std::optional<ui::Color> m_badgeColor;
    bool m_hasMenu = false;
    bool m_checked = false;
    bool m_menuOpen = false;
    bool m_hovered = false;
    bool m_pressed = false;
    double m_hoverProgress = 0.0;
    double m_hoverFrom = 0.0;
    double m_hoverTo = 0.0;
    std::unique_ptr<ui::Animation> m_hoverAnim;
};

MarkupToolbar::MarkupToolbar()
{
    // Group 1: Pointer & freehand tools
    m_tools.push_back({AnnotationTool::Select, addToolButton(AnnotationTool::Select, "select-cursor", "Select")});
    m_tools.push_back({AnnotationTool::Draw, addToolButton(AnnotationTool::Draw, "draw", "Draw")});
    m_tools.push_back({AnnotationTool::Highlight, addToolButton(AnnotationTool::Highlight, "highlight", "Highlight")});
    m_tools.push_back({AnnotationTool::Eraser, addToolButton(AnnotationTool::Eraser, "eraser", "Eraser")});

    // Group 2: Shapes & signature
    m_tools.push_back({AnnotationTool::Rectangle, addToolButton(AnnotationTool::Rectangle, "shape-rect", "Rectangle")});
    m_tools.push_back({AnnotationTool::Ellipse, addToolButton(AnnotationTool::Ellipse, "shape-ellipse", "Ellipse")});
    m_tools.push_back({AnnotationTool::Triangle, addToolButton(AnnotationTool::Triangle, "shape-triangle", "Triangle")});
    m_tools.push_back({AnnotationTool::Arrow, addToolButton(AnnotationTool::Arrow, "shape-arrow", "Arrow")});

    m_signature = addChild<ToolbarButton>();
    m_signature->setGlyph("signature", 16);
    m_signature->setHasMenu(true);
    m_signature->setToolTip(tr("Signature"));
    m_signature->onClicked = [this] {
        if (onSignatureClicked)
            onSignatureClicked();
    };

    // Group 3: Appearance (stroke width, solid fill, color)
    m_widthButton = addChild<ToolbarButton>();
    m_widthButton->setGlyph("line-width", 16);
    m_widthButton->setHasMenu(true);
    m_widthButton->setToolTip(tr("Stroke Width"));
    m_widthButton->onClicked = [this] { openWidthMenu(); };

    m_shapeFill = addChild<ToolbarButton>();
    m_shapeFill->setGlyph("shape-fill", 16);
    m_shapeFill->setToolTip(tr("Solid Fill Shapes"));
    m_shapeFill->onClicked = [this] {
        setShapeFilled(!m_shapeFilled);
        if (onShapeFilledChanged)
            onShapeFilledChanged(m_shapeFilled);
    };

    m_colorButton = addChild<ToolbarButton>();
    m_colorButton->setSwatchColor(m_color);
    m_colorButton->setToolTip(tr("Markup Color"));
    m_colorButton->onClicked = [this] { openColorMenu(); };

    // Group 4: Text & typography (text tool, font size, style, list)
    m_tools.push_back({AnnotationTool::Text, addToolButton(AnnotationTool::Text, "text-note", "Text Box")});

    m_fontSizeButton = addChild<ToolbarButton>();
    m_fontSizeButton->setTextLabel(formatSizeNumber(m_fontSize) + " pt");
    m_fontSizeButton->setHasMenu(true);
    m_fontSizeButton->setToolTip(tr("Font Size"));
    m_fontSizeButton->onClicked = [this] { openFontSizeMenu(); };

    m_textStyle = addChild<ToolbarButton>();
    m_textStyle->setGlyph("text-style", 16);
    m_textStyle->setHasMenu(true);
    m_textStyle->setToolTip(tr("Text Style & Background"));
    m_textStyle->onClicked = [this] { openTextStyleMenu(); };

    m_listButton = addChild<ToolbarButton>();
    m_listButton->setGlyph("text-bullet", 16);
    m_listButton->setHasMenu(true);
    m_listButton->setToolTip(tr("List Style"));
    m_listButton->onClicked = [this] { openListMenu(); };

    // Group 5: Undo & redo
    m_undo = addChild<ToolbarButton>();
    m_undo->setGlyph("undo", 16);
    m_undo->setToolTip(tr("Undo"));
    m_undo->setEnabled(false);
    m_undo->onClicked = [this] {
        if (onUndo)
            onUndo();
    };

    m_redo = addChild<ToolbarButton>();
    m_redo->setGlyph("redo", 16);
    m_redo->setToolTip(tr("Redo"));
    m_redo->setEnabled(false);
    m_redo->onClicked = [this] {
        if (onRedo)
            onRedo();
    };

    updateSelection();
}

MarkupToolbar::~MarkupToolbar() = default;

ui::View* MarkupToolbar::signatureButton() const { return m_signature; }
ui::View* MarkupToolbar::widthButton() const { return m_widthButton; }
ui::View* MarkupToolbar::shapeFillButton() const { return m_shapeFill; }
ui::View* MarkupToolbar::textStyleButton() const { return m_textStyle; }
ui::View* MarkupToolbar::listButton() const { return m_listButton; }
ui::View* MarkupToolbar::colorButton() const { return m_colorButton; }
ui::View* MarkupToolbar::fontSizeButton() const { return m_fontSizeButton; }
ui::RectF MarkupToolbar::colorRect() const { return m_colorButton ? m_colorButton->geometry() : ui::RectF {}; }
ui::RectF MarkupToolbar::fontSizeRect() const { return m_fontSizeButton ? m_fontSizeButton->geometry() : ui::RectF {}; }

ui::Window* MarkupToolbar::fontSizeDialogWindow() const
{
    return m_fontDialog ? m_fontDialog->window() : nullptr;
}

MarkupToolbar::ToolbarButton* MarkupToolbar::addToolButton(AnnotationTool tool, const char* glyph, const char* tooltip)
{
    ToolbarButton* button = addChild<ToolbarButton>();
    button->setGlyph(glyph, 16);
    button->setToolTip(tr(tooltip));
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
    m_colorButton->setSwatchColor(color);
}

void MarkupToolbar::setStrokeWidth(double width)
{
    m_strokeWidth = width;
    requestPaint();
}

void MarkupToolbar::setShapeFilled(bool filled)
{
    if (m_shapeFilled == filled)
        return;
    m_shapeFilled = filled;
    updateSelection();
}

void MarkupToolbar::setFontSize(double size)
{
    m_fontSize = std::clamp(size, 6.0, 200.0);
    m_fontSizeButton->setTextLabel(formatSizeNumber(m_fontSize) + " pt");
}

void MarkupToolbar::setTextBold(bool bold)
{
    if (m_textBold == bold)
        return;
    m_textBold = bold;
    updateSelection();
}

void MarkupToolbar::setTextBackgroundStyle(TextAnnotation::BackgroundStyle style)
{
    if (m_textBackgroundStyle == style)
        return;
    m_textBackgroundStyle = style;
    updateSelection();
}

void MarkupToolbar::setTextBackgroundColor(ui::Color color)
{
    m_textBackgroundColor = color;
    updateSelection();
}

void MarkupToolbar::setTextBorderColor(ui::Color color)
{
    m_textBorderColor = color;
    updateSelection();
}

void MarkupToolbar::setListStyle(TextAnnotation::ListStyle style)
{
    if (m_listStyle == style)
        return;
    m_listStyle = style;
    updateSelection();
}

void MarkupToolbar::setBulletMode(bool enabled)
{
    setListStyle(enabled ? TextAnnotation::ListStyle::Bullet : TextAnnotation::ListStyle::None);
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
    for (const ToolButton& tb : m_tools)
        tb.button->setChecked(tb.tool == m_tool);

    m_shapeFill->setChecked(m_shapeFilled);

    const bool styled = m_textBold || m_textBackgroundStyle != TextAnnotation::BackgroundStyle::None
                     || m_textBorderColor.a > 0;
    m_textStyle->setChecked(styled);
    if (m_textBackgroundStyle != TextAnnotation::BackgroundStyle::None && m_textBackgroundColor.a > 0)
        m_textStyle->setBadgeColor(m_textBackgroundColor);
    else if (m_textBorderColor.a > 0)
        m_textStyle->setBadgeColor(m_textBorderColor);
    else
        m_textStyle->setBadgeColor(std::nullopt);

    m_listButton->setChecked(m_listStyle != TextAnnotation::ListStyle::None);
    requestPaint();
}

void MarkupToolbar::populateColorMenu(ui::Menu* menu, ui::Color current, bool includeTransparent,
                                      const char* transparentLabel, std::function<void(ui::Color)> onPick)
{
    if (includeTransparent) {
        const size_t clearRow = menu->addItem(tr(transparentLabel), [onPick] { onPick(ui::Color {0, 0, 0, 0}); });
        menu->setItemChecked(clearRow, current.a == 0);
        menu->addSeparator();
    }
    for (const auto& entry : kMarkupColors) {
        const size_t row = menu->addItem(tr(entry.name), [onPick, col = entry.color] { onPick(col); });
        menu->setItemChecked(row, sameColor(entry.color, current));
    }
}

void MarkupToolbar::populateListMenu(ui::Menu* menu)
{
    const std::pair<const char*, TextAnnotation::ListStyle> options[] = {
            {"None", TextAnnotation::ListStyle::None},
            {"Bullets (•)", TextAnnotation::ListStyle::Bullet},
            {"Numbered (1, 2, 3)", TextAnnotation::ListStyle::Decimal},
            {"Alphabetical (a, b, c)", TextAnnotation::ListStyle::LowerAlpha},
            {"Roman (i, ii, iii)", TextAnnotation::ListStyle::LowerRoman},
    };
    for (const auto& [label, style] : options) {
        const size_t row = menu->addItem(tr(label), [this, style] {
            setListStyle(style);
            if (onListStyleSelected)
                onListStyleSelected(style);
        });
        menu->setItemChecked(row, m_listStyle == style);
    }
}

void MarkupToolbar::openWidthMenu()
{
    if (!window())
        return;
    m_popup = std::make_unique<ui::Menu>();
    m_widthButton->setMenuOpen(true);
    m_popup->onClosed = [this] {
        m_widthButton->setMenuOpen(false);
        if (onMenuClosed)
            onMenuClosed();
    };
    const std::pair<const char*, double> options[] = {
            {"Thin (2 pt)", 2.0},
            {"Medium (4 pt)", 4.0},
            {"Thick (7 pt)", 7.0},
    };
    size_t bestIndex = 0;
    double bestDiff = std::abs(m_strokeWidth - options[0].second);
    for (size_t i = 1; i < std::size(options); ++i) {
        const double diff = std::abs(m_strokeWidth - options[i].second);
        if (diff < bestDiff) {
            bestDiff = diff;
            bestIndex = i;
        }
    }
    for (size_t i = 0; i < std::size(options); ++i) {
        const auto& [label, width] = options[i];
        const size_t row = m_popup->addItem(tr(label), [this, w = width] {
            setStrokeWidth(w);
            if (onStrokeWidthSelected)
                onStrokeWidthSelected(w);
        });
        m_popup->setItemChecked(row, i == bestIndex);
    }
    const ui::RectF g = m_widthButton->geometry();
    m_popup->popup(window(), m_widthButton->mapToWindow({0, g.height + 2}));
}

void MarkupToolbar::openColorMenu()
{
    if (!window())
        return;
    m_popup = std::make_unique<ui::Menu>();
    m_colorButton->setMenuOpen(true);
    m_popup->onClosed = [this] {
        m_colorButton->setMenuOpen(false);
        if (onMenuClosed)
            onMenuClosed();
    };
    populateColorMenu(m_popup.get(), m_color, false, nullptr, [this](ui::Color col) {
        setColor(col);
        if (onColorSelected)
            onColorSelected(col);
    });
    const ui::RectF g = m_colorButton->geometry();
    m_popup->popup(window(), m_colorButton->mapToWindow({0, g.height + 2}));
}

void MarkupToolbar::openFontSizeMenu()
{
    if (!window())
        return;
    m_popup = std::make_unique<ui::Menu>();
    m_fontSizeButton->setMenuOpen(true);
    m_popup->onClosed = [this] {
        m_fontSizeButton->setMenuOpen(false);
        if (onMenuClosed)
            onMenuClosed();
    };
    static constexpr double presets[] = {8, 10, 12, 14, 16, 18, 24, 32, 48, 64, 72};
    bool matchedPreset = false;
    for (const double size : presets) {
        const bool match = std::abs(m_fontSize - size) < 0.1;
        if (match)
            matchedPreset = true;
        const size_t row = m_popup->addItem(formatSizeNumber(size) + " pt", [this, size] {
            setFontSize(size);
            if (onFontSizeSelected)
                onFontSizeSelected(size);
        });
        m_popup->setItemChecked(row, match);
    }
    m_popup->addSeparator();
    const std::string customLabel = matchedPreset ? std::string(tr("Custom…"))
                                                  : std::string(tr("Custom")) + " (" + formatSizeNumber(m_fontSize) + " pt)…";
    const size_t customRow = m_popup->addItem(customLabel, [this] { openCustomFontSizeDialog(); });
    if (!matchedPreset)
        m_popup->setItemChecked(customRow, true);
    const ui::RectF g = m_fontSizeButton->geometry();
    m_popup->popup(window(), m_fontSizeButton->mapToWindow({0, g.height + 2}));
}

void MarkupToolbar::openCustomFontSizeDialog()
{
    if (!window())
        return;
    m_fontDialog = std::make_unique<ui::DialogWindow>(window(), tr("Custom Font Size"), 320);
    m_fontDialog->setCloseVisible(false);
    m_fontDialog->window()->setBackgroundColor(ui::ColorId::SecondBackground);

    const auto closeDialog = [this] {
        if (m_fontDialog)
            m_fontDialog->close();
    };
    m_fontDialog->onClosed = [this] {
        m_fontDialog.reset();
        if (onMenuClosed)
            onMenuClosed();
    };
    m_fontDialog->window()->addShortcut(ui::NoModifier, ui::key::Escape, closeDialog);

    auto* content = m_fontDialog->setContent<CustomFontSizeContent>(
            m_fontSize,
            [this, closeDialog](double size) {
                setFontSize(size);
                if (onFontSizeSelected)
                    onFontSizeSelected(size);
                closeDialog();
            },
            closeDialog);
    content->field()->setFocus();
    content->field()->selectAll();
    m_fontDialog->show();
}

void MarkupToolbar::openTextStyleMenu()
{
    if (!window())
        return;
    m_popup = std::make_unique<ui::Menu>();
    m_textStyle->setMenuOpen(true);
    m_popup->onClosed = [this] {
        m_textStyle->setMenuOpen(false);
        if (onMenuClosed)
            onMenuClosed();
    };

    const size_t boldRow = m_popup->addItem(tr("Bold"), [this] {
        setTextBold(!m_textBold);
        if (onTextBoldChanged)
            onTextBoldChanged(m_textBold);
    });
    m_popup->setItemChecked(boldRow, m_textBold);

    m_popup->addSeparator();

    const std::pair<const char*, TextAnnotation::BackgroundStyle> styles[] = {
            {"No Background", TextAnnotation::BackgroundStyle::None},
            {"Solid Background", TextAnnotation::BackgroundStyle::Solid},
            {"Rounded Background", TextAnnotation::BackgroundStyle::Rounded},
            {"Bordered Box", TextAnnotation::BackgroundStyle::Bordered},
    };
    for (const auto& [label, style] : styles) {
        const size_t row = m_popup->addItem(tr(label), [this, style] {
            setTextBackgroundStyle(style);
            if (onTextBackgroundStyleSelected)
                onTextBackgroundStyleSelected(style);
        });
        m_popup->setItemChecked(row, m_textBackgroundStyle == style);
    }

    m_popup->addSeparator();

    ui::Menu* bgMenu = m_popup->addSubmenu(tr("Background Color"));
    populateColorMenu(bgMenu, m_textBackgroundColor, true, "Transparent", [this](ui::Color col) {
        setTextBackgroundColor(col);
        if (onTextBackgroundColorSelected)
            onTextBackgroundColorSelected(col);
    });

    ui::Menu* borderMenu = m_popup->addSubmenu(tr("Border Color"));
    populateColorMenu(borderMenu, m_textBorderColor, true, "None (No Border)", [this](ui::Color col) {
        setTextBorderColor(col);
        if (onTextBorderColorSelected)
            onTextBorderColorSelected(col);
    });

    ui::Menu* listMenu = m_popup->addSubmenu(tr("List Style"));
    populateListMenu(listMenu);

    const ui::RectF g = m_textStyle->geometry();
    m_popup->popup(window(), m_textStyle->mapToWindow({0, g.height + 2}));
}

void MarkupToolbar::openListMenu()
{
    if (!window())
        return;
    m_popup = std::make_unique<ui::Menu>();
    m_listButton->setMenuOpen(true);
    m_popup->onClosed = [this] {
        m_listButton->setMenuOpen(false);
        if (onMenuClosed)
            onMenuClosed();
    };
    populateListMenu(m_popup.get());
    const ui::RectF g = m_listButton->geometry();
    m_popup->popup(window(), m_listButton->mapToWindow({0, g.height + 2}));
}

void MarkupToolbar::layout()
{
    const ui::Theme& theme = ui::Theme::current();
    const double w = geometry().width;
    const double h = geometry().height;

    const bool compact = w < 630;
    const bool tight = w < 540;
    const double btnSize = tight ? 22.0 : (compact ? 24.0 : ui::HeaderButtonGroup::kSegment);
    const double menuBtnW = tight ? 26.0 : (compact ? 28.0 : 32.0);
    const double btnGap = tight ? 1.0 : (compact ? 2.0 : std::max(1.0, std::round(theme.smallSpacing * 0.5)));
    const double divGap = tight ? 2.0 : (compact ? 4.0 : theme.smallSpacing);
    const double fontW = tight ? 38.0 : (compact ? 42.0 : 48.0);
    const double y = centeredStart(h, btnSize);

    // Group 1: Pointer & freehand (Select, Draw, Highlight, Eraser)
    // Group 2: Shapes & signature (Rect, Ellipse, Triangle, Arrow, Signature▾)
    // Group 3: Appearance (Width▾, SolidFill, Color)
    // Group 4: Text & typography (Text, FontSize▾, TextStyle▾, List▾)
    // Group 5: History (Undo, Redo)
    const double group1W = 4 * btnSize + 3 * btnGap;
    const double group2W = 4 * btnSize + menuBtnW + 4 * btnGap;
    const double group3W = menuBtnW + 2 * btnSize + 2 * btnGap;
    const double group4W = btnSize + fontW + 2 * menuBtnW + 3 * btnGap;
    const double group5W = 2 * btnSize + btnGap;
    const double totalW = group1W + group2W + group3W + group4W + group5W + 4 * (2 * divGap + 1);

    double x = std::max(theme.smallSpacing, centeredStart(w, totalW));
    m_dividers.clear();

    // Group 1: Select, Draw, Highlight, Eraser
    for (size_t i = 0; i < 4; ++i) {
        m_tools[i].button->setGeometry({x, y, btnSize, btnSize});
        x += btnSize + btnGap;
    }
    x -= btnGap;
    m_dividers.push_back(x + divGap);
    x += 2 * divGap + 1;

    // Group 2: Rect, Ellipse, Triangle, Arrow, Signature
    for (size_t i = 4; i < 8; ++i) {
        m_tools[i].button->setGeometry({x, y, btnSize, btnSize});
        x += btnSize + btnGap;
    }
    m_signature->setGeometry({x, y, menuBtnW, btnSize});
    x += menuBtnW;
    m_dividers.push_back(x + divGap);
    x += 2 * divGap + 1;

    // Group 3: Width, SolidFill, Color
    m_widthButton->setGeometry({x, y, menuBtnW, btnSize});
    x += menuBtnW + btnGap;
    m_shapeFill->setGeometry({x, y, btnSize, btnSize});
    x += btnSize + btnGap;
    m_colorButton->setGeometry({x, y, btnSize, btnSize});
    x += btnSize;
    m_dividers.push_back(x + divGap);
    x += 2 * divGap + 1;

    // Group 4: Text, FontSize, TextStyle, List
    m_tools[8].button->setGeometry({x, y, btnSize, btnSize});
    x += btnSize + btnGap;
    m_fontSizeButton->setGeometry({x, y, fontW, btnSize});
    x += fontW + btnGap;
    m_textStyle->setGeometry({x, y, menuBtnW, btnSize});
    x += menuBtnW + btnGap;
    m_listButton->setGeometry({x, y, menuBtnW, btnSize});
    x += menuBtnW;
    m_dividers.push_back(x + divGap);
    x += 2 * divGap + 1;

    // Group 5: Undo, Redo
    m_undo->setGeometry({x, y, btnSize, btnSize});
    x += btnSize + btnGap;
    m_redo->setGeometry({x, y, btnSize, btnSize});
}

void MarkupToolbar::paint(ui::Painter& painter)
{
    const ui::RectF rect = localRect();
    const ui::Window* win = window();
    const bool dark = win ? win->headerDarkMode() : ui::Theme::current().darkMode;
    const ui::Color sep = ui::ColorProvider::forMode(dark).get(ui::ColorId::HeaderSeparator);
    const double line = 1.0 / painter.scale();
    painter.drawHorizontalLine(0, 0, rect.width, sep.withAlpha((sep.a / 255.0) * 0.5));
    (void)line;

    const double divHeight = geometry().width < 525 ? 12.0 : 14.0;
    const double divY = centeredStart(rect.height, divHeight);
    for (const double dx : m_dividers)
        painter.drawVerticalLine(dx, divY, divHeight, sep);
}