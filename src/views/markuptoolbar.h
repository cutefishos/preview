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
class DialogWindow;
class Window;
}

// Centered PDF markup toolbar using unified toolbar controls:
// [Select Draw Highlight Eraser] | [Rect Ellipse Triangle Arrow Text Signature] |
// [Width Fill Color] | [FontSize TextStyle List] | [Undo Redo]
class MarkupToolbar : public cutefish::ui::View
{
public:
    class ToolbarButton;

    static constexpr double kHeight = 38;

    MarkupToolbar();
    ~MarkupToolbar() override;

    void setTool(AnnotationTool tool);
    AnnotationTool tool() const { return m_tool; }

    void setColor(cutefish::ui::Color color);
    cutefish::ui::Color color() const { return m_color; }

    void setStrokeWidth(double width);
    double strokeWidth() const { return m_strokeWidth; }

    void setShapeFilled(bool filled);
    bool shapeFilled() const { return m_shapeFilled; }

    void setFontSize(double size);
    double fontSize() const { return m_fontSize; }

    void setTextBold(bool bold);
    bool textBold() const { return m_textBold; }

    void setTextBackgroundStyle(TextAnnotation::BackgroundStyle style);
    TextAnnotation::BackgroundStyle textBackgroundStyle() const { return m_textBackgroundStyle; }

    void setTextBackgroundColor(cutefish::ui::Color color);
    cutefish::ui::Color textBackgroundColor() const { return m_textBackgroundColor; }

    void setTextBorderColor(cutefish::ui::Color color);
    cutefish::ui::Color textBorderColor() const { return m_textBorderColor; }

    void setListStyle(TextAnnotation::ListStyle style);
    TextAnnotation::ListStyle listStyle() const { return m_listStyle; }

    void setBulletMode(bool enabled);
    bool bulletMode() const { return m_listStyle == TextAnnotation::ListStyle::Bullet; }

    void setUndoRedoEnabled(bool canUndo, bool canRedo);
    void retranslate();
    void openCustomFontSizeDialog();

    cutefish::ui::View* signatureButton() const;
    cutefish::ui::View* widthButton() const;
    cutefish::ui::View* shapeFillButton() const;
    cutefish::ui::View* textStyleButton() const;
    cutefish::ui::View* listButton() const;
    cutefish::ui::View* bulletButton() const { return listButton(); }
    cutefish::ui::View* colorButton() const;
    cutefish::ui::View* fontSizeButton() const;
    cutefish::ui::RectF colorRect() const;
    cutefish::ui::RectF fontSizeRect() const;
    bool hasFontSizeDialog() const { return m_fontDialog != nullptr; }
    cutefish::ui::Window* fontSizeDialogWindow() const;
    cutefish::ui::Menu* activeMenu() const { return m_popup.get(); }

    bool acceptsPointer() const override { return true; }

    std::function<void(AnnotationTool)> onToolSelected;
    std::function<void(cutefish::ui::Color)> onColorSelected;
    std::function<void(double)> onStrokeWidthSelected;
    std::function<void(bool)> onShapeFilledChanged;
    std::function<void(double)> onFontSizeSelected;
    std::function<void(bool)> onTextBoldChanged;
    std::function<void(TextAnnotation::BackgroundStyle)> onTextBackgroundStyleSelected;
    std::function<void(cutefish::ui::Color)> onTextBackgroundColorSelected;
    std::function<void(cutefish::ui::Color)> onTextBorderColorSelected;
    std::function<void(TextAnnotation::ListStyle)> onListStyleSelected;
    std::function<void()> onBulletClicked;
    std::function<void()> onMenuClosed;
    std::function<void()> onSignatureClicked;
    std::function<void()> onUndo;
    std::function<void()> onRedo;

protected:
    void layout() override;
    void paint(cutefish::ui::Painter& painter) override;

private:
    struct ToolButton
    {
        AnnotationTool tool;
        ToolbarButton* button;
    };

    ToolbarButton* addToolButton(AnnotationTool tool, const char* glyph, const char* tooltip);
    void updateSelection();
    void openWidthMenu();
    void openColorMenu();
    void openFontSizeMenu();
    void openTextStyleMenu();
    void openListMenu();
    void populateListMenu(cutefish::ui::Menu* menu);
    void populateColorMenu(cutefish::ui::Menu* menu, cutefish::ui::Color current, bool includeTransparent,
                           const char* transparentLabel, std::function<void(cutefish::ui::Color)> onPick);

    AnnotationTool m_tool = AnnotationTool::Select;
    cutefish::ui::Color m_color {255, 59, 48, 255};
    double m_strokeWidth = 3.0;
    bool m_shapeFilled = false;
    double m_fontSize = 14.0;
    bool m_textBold = false;
    TextAnnotation::BackgroundStyle m_textBackgroundStyle = TextAnnotation::BackgroundStyle::None;
    cutefish::ui::Color m_textBackgroundColor {255, 255, 255, 255};
    cutefish::ui::Color m_textBorderColor {0, 0, 0, 0};
    TextAnnotation::ListStyle m_listStyle = TextAnnotation::ListStyle::None;

    std::vector<ToolButton> m_tools;
    ToolbarButton* m_signature = nullptr;
    ToolbarButton* m_widthButton = nullptr;
    ToolbarButton* m_shapeFill = nullptr;
    ToolbarButton* m_colorButton = nullptr;
    ToolbarButton* m_fontSizeButton = nullptr;
    ToolbarButton* m_textStyle = nullptr;
    ToolbarButton* m_listButton = nullptr;
    ToolbarButton* m_undo = nullptr;
    ToolbarButton* m_redo = nullptr;
    std::vector<double> m_dividers;
    std::unique_ptr<cutefish::ui::Menu> m_popup;
    std::unique_ptr<cutefish::ui::DialogWindow> m_fontDialog;
};