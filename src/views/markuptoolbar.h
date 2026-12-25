// SPDX-FileCopyrightText: 2026 Reion Wong <reionwong@gmail.com>
// SPDX-License-Identifier: BSD-3-Clause

#pragma once

#include "pdfannotations.h"

#include "ui/geometry.h"
#include "ui/menu.h"
#include "ui/view.h"

#include <functional>
#include <memory>
#include <vector>

namespace cutefish::ui {
class HeaderButton;
}

// macOS-style centered PDF markup toolbar using native Cutefish controls:
// [Select Draw Highlight Eraser] | [Rect Arrow Text Signature] | [Width Color] | [Undo Redo]
class MarkupToolbar : public cutefish::ui::View
{
public:
    static constexpr double kHeight = 38;

    MarkupToolbar();

    void setTool(AnnotationTool tool);
    AnnotationTool tool() const { return m_tool; }

    void setColor(cutefish::ui::Color color);
    cutefish::ui::Color color() const { return m_color; }

    void setStrokeWidth(double width);
    double strokeWidth() const { return m_strokeWidth; }

    void setUndoRedoEnabled(bool canUndo, bool canRedo);
    void retranslate();

    cutefish::ui::HeaderButton* signatureButton() const { return m_signature; }
    bool acceptsPointer() const override { return true; }

    std::function<void(AnnotationTool)> onToolSelected;
    std::function<void(cutefish::ui::Color)> onColorSelected;
    std::function<void(double)> onStrokeWidthSelected;
    std::function<void()> onSignatureClicked;
    std::function<void()> onUndo;
    std::function<void()> onRedo;

protected:
    void layout() override;
    void paint(cutefish::ui::Painter& painter) override;
    void pointerPress(const cutefish::ui::PointerEvent& event) override;

private:
    struct ToolButton
    {
        AnnotationTool tool;
        cutefish::ui::HeaderButton* button;
    };

    cutefish::ui::HeaderButton* addToolButton(AnnotationTool tool, const char* glyph);
    void updateSelection();
    void openWidthMenu();
    void openColorMenu();

    AnnotationTool m_tool = AnnotationTool::Select;
    cutefish::ui::Color m_color {255, 59, 48, 255};
    double m_strokeWidth = 3.0;
    std::vector<ToolButton> m_tools;
    cutefish::ui::HeaderButton* m_signature = nullptr;
    cutefish::ui::HeaderButton* m_widthButton = nullptr;
    cutefish::ui::HeaderButton* m_undo = nullptr;
    cutefish::ui::HeaderButton* m_redo = nullptr;
    cutefish::ui::RectF m_colorRect;
    std::vector<double> m_dividers;
    std::unique_ptr<cutefish::ui::Menu> m_popup;
};
