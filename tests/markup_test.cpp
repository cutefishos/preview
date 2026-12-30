// SPDX-FileCopyrightText: 2026 Reion Wong <reionwong@gmail.com>
// SPDX-License-Identifier: BSD-3-Clause

#include "application.h"
#include "markuptoolbar.h"
#include "pdfannotations.h"
#include "pdfpage.h"
#include "pdfview.h"
#include "pdfwriter.h"
#include "previewsettings.h"
#include "previewwindow.h"
#include "testutil.h"
#include "waitfor.h"

#include "cutefish/pdf/document.h"
#include "ui/application.h"
#include "ui/header_button.h"
#include "ui/image.h"
#include "ui/keys.h"
#include "ui/menu.h"
#include "ui/test_input.h"
#include "ui/theme.h"
#include "ui/window.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <string>
#include <zlib.h>

using namespace cutefish::ui;
using namespace std::chrono_literals;

namespace {

std::string simplePdf()
{
    const std::string page = "/Type /Page /Parent 2 0 R /MediaBox [0 0 300 200] /Resources << /Font << /F1 4 0 R >> >>";
    return pdfOf({
        "<< /Type /Catalog /Pages 2 0 R >>",
        "<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
        "<< " + page + " /Contents 5 0 R >>",
        "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>",
        pdfStream("BT /F1 12 Tf 30 100 Td (Hello Markup) Tj ET"),
    });
}

std::string makeSignaturePng(const std::filesystem::path& path)
{
    Image img(40, 20);
    for (int y = 0; y < 20; ++y) {
        for (int x = 0; x < 40; ++x) {
            if (y >= 6 && y <= 13)
                img.setPixel(x, y, Color {0, 0, 200, 255});
            else
                img.setPixel(x, y, Color {0, 0, 0, 0});
        }
    }
    img.savePng(path.string());
    return path.string();
}

} // namespace

TEST(MarkupCoreTest, AnnotationsAddEraseUndoRedoAndDirtyState)
{
    PdfAnnotations anns;
    EXPECT_FALSE(anns.isDirty());
    EXPECT_FALSE(anns.canUndo());

    InkAnnotation ink1;
    ink1.points = {{10, 10}, {50, 10}};
    ink1.color = Color {255, 0, 0, 255};
    ink1.strokeWidth = 3.0;
    const uint64_t id1 = anns.add(0, ink1);

    InkAnnotation ink2;
    ink2.points = {{10, 100}, {50, 100}};
    const uint64_t id2 = anns.add(0, ink2);

    EXPECT_TRUE(anns.isDirty());
    EXPECT_TRUE(anns.canUndo());
    EXPECT_EQ(anns.forPage(0).size(), 2u);

    // Erase across ink1 only.
    EXPECT_TRUE(anns.eraseAlong(0, {30, 5}, {30, 15}, 4.0));
    EXPECT_EQ(anns.find(id1), nullptr);
    EXPECT_NE(anns.find(id2), nullptr);

    anns.undo();
    EXPECT_NE(anns.find(id1), nullptr);
    EXPECT_TRUE(anns.canRedo());

    anns.redo();
    EXPECT_EQ(anns.find(id1), nullptr);

    anns.markSaved();
    EXPECT_FALSE(anns.isDirty());
}

TEST(MarkupCoreTest, PdfWriterSavesAnnotationsAndPngSignatureVisibleToPdfium)
{
    TemporaryDir dir;
    const std::string pdfPath = writeFile(dir.filePath("doc.pdf"), simplePdf());
    const std::string pngPath = makeSignaturePng(dir.filePath("sig.png"));
    const std::string outPath = dir.filePath("saved.pdf");

    PdfAnnotations anns;
    InkAnnotation ink;
    ink.points = {{20, 40}, {120, 40}};
    ink.color = Color {255, 0, 0, 255};
    ink.strokeWidth = 6.0;
    anns.add(0, ink);

    HighlightAnnotation hl;
    hl.rects = {{20, 70, 100, 16}};
    hl.color = Color {255, 204, 0, 96};
    anns.add(0, hl);

    ShapeAnnotation rect;
    rect.kind = ShapeAnnotation::Kind::Rectangle;
    rect.start = {150, 20};
    rect.end = {220, 60};
    rect.color = Color {0, 122, 255, 255};
    rect.strokeWidth = 3.0;
    anns.add(0, rect);

    TextAnnotation note;
    note.rect = {20, 130, 140, 30};
    note.text = "Approved";
    note.color = Color {0, 0, 0, 255};
    anns.add(0, note);

    SignatureAnnotation sig;
    sig.pngPath = pngPath;
    sig.image = Image::fromFile(pngPath);
    sig.rect = {160, 100, 80, 40};
    ASSERT_FALSE(sig.image.isNull());
    anns.add(0, std::move(sig));

    std::string err;
    ASSERT_TRUE(PdfWriter::save(pdfPath, outPath, anns, &err)) << err;

    auto opened = cutefish::pdf::Document::open(outPath);
    ASSERT_EQ(opened.status, cutefish::pdf::Document::Status::Opened);
    ASSERT_EQ(opened.document->pageCount(), 1);

    const auto bmp = opened.document->render(0, 1.0, {0, 0, 300, 200});
    ASSERT_FALSE(bmp.isNull());
    // Ink stroke at (70, 40) should be red.
    const uint32_t inkPixel = bmp.pixels[40 * 300 + 70];
    EXPECT_GT((inkPixel >> 16) & 0xff, 200u);
    EXPECT_LT((inkPixel >> 8) & 0xff, 50u);
    // Signature middle at (200, 120) should be blue.
    const uint32_t sigPixel = bmp.pixels[120 * 300 + 200];
    EXPECT_GT(sigPixel & 0xff, 150u);
    EXPECT_LT((sigPixel >> 16) & 0xff, 50u);

    // Second incremental update on top of already-saved PDF must also succeed.
    PdfAnnotations anns2;
    InkAnnotation ink2;
    ink2.points = {{20, 180}, {100, 180}};
    ink2.color = Color {0, 200, 0, 255};
    ink2.strokeWidth = 6.0;
    anns2.add(0, ink2);
    ASSERT_TRUE(PdfWriter::save(outPath, outPath, anns2, &err)) << err;

    auto reopened = cutefish::pdf::Document::open(outPath);
    ASSERT_EQ(reopened.status, cutefish::pdf::Document::Status::Opened);
    const auto bmp2 = reopened.document->render(0, 1.0, {0, 0, 300, 200});
    const uint32_t greenPixel = bmp2.pixels[180 * 300 + 60];
    EXPECT_GT((greenPixel >> 8) & 0xff, 150u);
}

TEST(MarkupUiTest, MarkupToolbarSignatureAndSaveInWindow)
{
    TemporaryDir dir;
    const std::string pdfPath = writeFile(dir.filePath("sample.pdf"), simplePdf());
    const std::string pngPath = makeSignaturePng(dir.filePath("sig.png"));

    PreviewSettings settings(dir.filePath("settings.conf"));
    ::Application app(settings);
    PreviewWindow win(app);
    win.show({pdfPath});
    ASSERT_TRUE(waitFor(cutefish::ui::Application::instance()->loop(),
                        [&] { return win.pdfPage() && win.pdfPage()->isReady(); }, 3000ms));

    EXPECT_FALSE(win.hasInfoOpen());
    win.showInfo();
    EXPECT_TRUE(win.hasInfoOpen());
    win.showInfo();
    EXPECT_FALSE(win.hasInfoOpen());

    EXPECT_FALSE(win.markupShown());
    const double baseInset = win.pdfPage()->view()->topInset();
    win.toggleMarkup();
    EXPECT_TRUE(win.markupShown());
    EXPECT_GT(win.pdfPage()->view()->topInset(), baseInset);

    // Clicking on the MarkupToolbar (e.g. a color swatch) must not fall through to PdfView.
    MarkupToolbar* tb = win.pdfPage()->markupToolbar();
    EXPECT_TRUE(tb->acceptsPointer());
    tb->setTool(AnnotationTool::Draw);
    win.pdfPage()->view()->setTool(AnnotationTool::Draw);
    const RectF tbGeom = tb->geometry();
    // Click near the middle of the toolbar where color swatches sit.
    const PointF swatchClick = tb->mapToWindow({tbGeom.width * 0.5, tbGeom.height * 0.5});
    TestInput::click(win.window(), swatchClick);
    EXPECT_EQ(win.pdfPage()->annotations().all().size(), 0u);

    win.placeSignature(pngPath);
    EXPECT_EQ(win.pdfPage()->annotations().all().size(), 1u);
    EXPECT_TRUE(win.pdfPage()->annotations().isDirty());
    EXPECT_EQ(win.titleText(), "sample.pdf*");
    EXPECT_EQ(settings.signatures().size(), 1u);

    // Closing while dirty should show the native save confirmation dialog instead of closing.
    EXPECT_FALSE(win.hasUnsavedPrompt());
    win.close();
    EXPECT_TRUE(win.hasUnsavedPrompt());

    win.pdfPage()->view()->zoomTo(4.0, win.pdfPage()->view()->center(), false);
    const PointF scrollBefore {0, 42};
    win.pdfPage()->view()->setScrollPosition(scrollBefore);
    ASSERT_GT(win.pdfPage()->view()->scrollPosition().y, 0.0);
    const double yBefore = win.pdfPage()->view()->scrollPosition().y;
    EXPECT_TRUE(win.savePdf());
    EXPECT_FALSE(win.pdfPage()->annotations().isDirty());
    EXPECT_EQ(win.titleText(), "sample.pdf");
    // Seamless save: view is not reloaded, scroll position and undo stack stay intact.
    EXPECT_EQ(win.pdfPage()->view()->scrollPosition().y, yBefore);
    EXPECT_TRUE(win.pdfPage()->annotations().canUndo());
    // Wait past ImageSequence settle (150ms) to ensure no reload or close occurs.
    waitFor(cutefish::ui::Application::instance()->loop(), [] { return false; }, 250ms);
    EXPECT_FALSE(win.isWelcome());
    EXPECT_TRUE(win.pdfPage()->isReady());
    EXPECT_EQ(win.pdfPage()->view()->scrollPosition().y, yBefore);
    EXPECT_EQ(win.currentPath(), pdfPath);
}

TEST(MarkupCoreTest, WhiteColorSolidShapesTextBackgroundsAndBulletsInPdfWriter)
{
    TemporaryDir dir;
    const std::string pdfPath = writeFile(dir.filePath("doc.pdf"), simplePdf());
    const std::string outPath = dir.filePath("saved.pdf");

    PdfAnnotations anns;

    // Solid black rectangle background on page.
    ShapeAnnotation blackRect;
    blackRect.kind = ShapeAnnotation::Kind::Rectangle;
    blackRect.start = {10, 10};
    blackRect.end = {130, 90};
    blackRect.color = Color {28, 28, 30, 255};
    blackRect.filled = true;
    const uint64_t blackId = anns.add(0, blackRect);
    ASSERT_NE(anns.hitTest(0, {70, 50}, 2.0), nullptr);
    EXPECT_EQ(anns.hitTest(0, {70, 50}, 2.0)->id, blackId);

    // White ink stroke on top of the black rectangle.
    InkAnnotation whiteInk;
    whiteInk.points = {{20, 30}, {110, 30}};
    whiteInk.color = Color {255, 255, 255, 255};
    whiteInk.strokeWidth = 6.0;
    anns.add(0, whiteInk);

    // White solid ellipse on top of the black rectangle.
    ShapeAnnotation whiteEllipse;
    whiteEllipse.kind = ShapeAnnotation::Kind::Ellipse;
    whiteEllipse.start = {25, 45};
    whiteEllipse.end = {85, 80};
    whiteEllipse.color = Color {255, 255, 255, 255};
    whiteEllipse.filled = true;
    const uint64_t ellipseId = anns.add(0, whiteEllipse);
    ASSERT_NE(anns.hitTest(0, {55, 62}, 2.0), nullptr);
    EXPECT_EQ(anns.hitTest(0, {55, 62}, 2.0)->id, ellipseId);

    // Solid blue rectangle & solid green ellipse.
    ShapeAnnotation blueRect;
    blueRect.kind = ShapeAnnotation::Kind::Rectangle;
    blueRect.start = {150, 20};
    blueRect.end = {230, 60};
    blueRect.color = Color {0, 122, 255, 255};
    blueRect.filled = true;
    anns.add(0, blueRect);

    ShapeAnnotation greenEllipse;
    greenEllipse.kind = ShapeAnnotation::Kind::Ellipse;
    greenEllipse.start = {150, 80};
    greenEllipse.end = {230, 130};
    greenEllipse.color = Color {52, 199, 89, 255};
    greenEllipse.filled = true;
    anns.add(0, greenEllipse);

    // Multi-line bulleted text with solid yellow background and red border.
    TextAnnotation note;
    note.rect = {10, 120, 130, 60};
    note.text = "\xE2\x80\xA2 First\n\xE2\x80\xA2 Second";
    note.color = Color {28, 28, 30, 255};
    note.fontSize = 14.0;
    note.bold = true;
    note.backgroundStyle = TextAnnotation::BackgroundStyle::Solid;
    note.backgroundColor = Color {255, 204, 0, 255};
    note.borderColor = Color {255, 59, 48, 255};
    anns.add(0, note);

    // Solid purple triangle in bottom-right.
    ShapeAnnotation tri;
    tri.kind = ShapeAnnotation::Kind::Triangle;
    tri.start = {240, 120};
    tri.end = {290, 180};
    tri.color = Color {175, 82, 222, 255};
    tri.filled = true;
    const uint64_t triId = anns.add(0, tri);
    ASSERT_NE(anns.hitTest(0, {265, 160}, 2.0), nullptr);
    EXPECT_EQ(anns.hitTest(0, {265, 160}, 2.0)->id, triId);
    EXPECT_EQ(anns.hitTest(0, {242, 122}, 1.0), nullptr);

    std::string err;
    ASSERT_TRUE(PdfWriter::save(pdfPath, outPath, anns, &err)) << err;

    auto opened = cutefish::pdf::Document::open(outPath);
    ASSERT_EQ(opened.status, cutefish::pdf::Document::Status::Opened);
    const auto bmp = opened.document->render(0, 1.0, {0, 0, 300, 200});
    ASSERT_FALSE(bmp.isNull());

    auto pxAt = [&](int x, int y) { return bmp.pixels[size_t(y) * 300 + size_t(x)]; };
    // Black rectangle interior at (15, 15).
    EXPECT_LT((pxAt(15, 15) >> 16) & 0xff, 45u);
    EXPECT_LT((pxAt(15, 15) >> 8) & 0xff, 45u);
    // White ink over black at (65, 30).
    EXPECT_GT((pxAt(65, 30) >> 16) & 0xff, 230u);
    EXPECT_GT((pxAt(65, 30) >> 8) & 0xff, 230u);
    EXPECT_GT(pxAt(65, 30) & 0xff, 230u);
    // White solid ellipse center over black at (55, 62).
    EXPECT_GT((pxAt(55, 62) >> 16) & 0xff, 230u);
    EXPECT_GT((pxAt(55, 62) >> 8) & 0xff, 230u);
    EXPECT_GT(pxAt(55, 62) & 0xff, 230u);
    // Blue solid rectangle center at (190, 40).
    EXPECT_GT(pxAt(190, 40) & 0xff, 200u);
    EXPECT_LT((pxAt(190, 40) >> 16) & 0xff, 30u);
    // Green solid ellipse center at (190, 105).
    EXPECT_GT((pxAt(190, 105) >> 8) & 0xff, 160u);
    EXPECT_LT((pxAt(190, 105) >> 16) & 0xff, 80u);
    // Yellow text background interior at (14, 174) and red border at (10, 150).
    EXPECT_GT((pxAt(14, 174) >> 16) & 0xff, 220u);
    EXPECT_GT((pxAt(14, 174) >> 8) & 0xff, 180u);
    EXPECT_LT(pxAt(14, 174) & 0xff, 40u);
    EXPECT_GT((pxAt(10, 150) >> 16) & 0xff, 200u);
    EXPECT_LT((pxAt(10, 150) >> 8) & 0xff, 100u);
    // Solid purple triangle center at (265, 160).
    EXPECT_GT((pxAt(265, 160) >> 16) & 0xff, 140u);
    EXPECT_GT(pxAt(265, 160) & 0xff, 180u);
    EXPECT_LT((pxAt(265, 160) >> 8) & 0xff, 120u);
}

TEST(MarkupUiTest, LiveTextBoxMultiLineBulletsCustomFontSizeAndSolidShape)
{
    TemporaryDir dir;
    const std::string pdfPath = writeFile(dir.filePath("sample.pdf"), simplePdf());

    PreviewSettings settings(dir.filePath("settings.conf"));
    ::Application app(settings);
    PreviewWindow win(app);
    win.show({pdfPath});
    ASSERT_TRUE(waitFor(cutefish::ui::Application::instance()->loop(),
                        [&] { return win.pdfPage() && win.pdfPage()->isReady(); }, 3000ms));

    win.toggleMarkup();
    ASSERT_TRUE(win.markupShown());
    TestInput::configure(win.window(), 900, 600, {});
    TestInput::presentFrame(win.window());
    TestInput::setKeyboardFocus(win.window(), true);

    PdfView* view = win.pdfPage()->view();
    MarkupToolbar* tb = win.pdfPage()->markupToolbar();

    // Verify unified height & vertical alignment across all toolbar controls.
    const RectF sigRect = tb->signatureButton()->geometry();
    const RectF fillRect = tb->shapeFillButton()->geometry();
    const RectF colorBtnRect = tb->colorButton()->geometry();
    const RectF fontBtnRect = tb->fontSizeButton()->geometry();
    const RectF styleRect = tb->textStyleButton()->geometry();
    const RectF listBtnRect = tb->listButton()->geometry();
    EXPECT_DOUBLE_EQ(sigRect.height, fillRect.height);
    EXPECT_DOUBLE_EQ(fillRect.height, colorBtnRect.height);
    EXPECT_DOUBLE_EQ(colorBtnRect.height, fontBtnRect.height);
    EXPECT_DOUBLE_EQ(fontBtnRect.height, styleRect.height);
    EXPECT_DOUBLE_EQ(styleRect.height, listBtnRect.height);
    EXPECT_DOUBLE_EQ(sigRect.y, fillRect.y);
    EXPECT_DOUBLE_EQ(fillRect.y, colorBtnRect.y);
    EXPECT_DOUBLE_EQ(colorBtnRect.y, fontBtnRect.y);
    EXPECT_DOUBLE_EQ(fontBtnRect.y, styleRect.y);
    EXPECT_DOUBLE_EQ(styleRect.y, listBtnRect.y);

    tb->setTool(AnnotationTool::Text);
    view->setTool(AnnotationTool::Text);

    // Click directly on the PDF page to start live inline editing (no separate input card).
    const PointF pagePt = view->viewPoint(0, {60, 50});
    const PointF winPt = view->mapToWindow(pagePt);
    TestInput::click(win.window(), winPt);
    ASSERT_TRUE(view->isEditingText());

    // Clicking the List button opens the List Style menu (None, Bullets, 123, abc, i/ii/iii).
    const RectF listGeom = tb->listButton()->geometry();
    TestInput::click(win.window(), tb->listButton()->mapToWindow({listGeom.width * 0.5, listGeom.height * 0.5}));
    ASSERT_NE(tb->activeMenu(), nullptr);
    ASSERT_TRUE(tb->activeMenu()->isOpen());
    tb->activeMenu()->close();

    // Activate Bullet list from the menu action, type multi-line items, and verify Return continuation.
    tb->setListStyle(TextAnnotation::ListStyle::Bullet);
    if (tb->onListStyleSelected)
        tb->onListStyleSelected(TextAnnotation::ListStyle::Bullet);
    EXPECT_EQ(view->liveText(), "\xE2\x80\xA2 ");

    TestInput::typeText(win.window(), "First item");
    TestInput::typeKey(win.window(), key::Return);
    EXPECT_EQ(view->liveText(), "\xE2\x80\xA2 First item\n\xE2\x80\xA2 ");

    TestInput::typeText(win.window(), "Second item");
    TestInput::typeKey(win.window(), key::Return);
    TestInput::typeKey(win.window(), key::Return); // Exits empty bullet line
    TestInput::typeText(win.window(), "Third plain line");
    EXPECT_EQ(view->liveText(), "\xE2\x80\xA2 First item\n\xE2\x80\xA2 Second item\nThird plain line");

    // Set text background style, white background color, blue border color, and bold while live box is open.
    tb->setTextBold(true);
    if (tb->onTextBoldChanged)
        tb->onTextBoldChanged(true);
    tb->setTextBackgroundStyle(TextAnnotation::BackgroundStyle::Rounded);
    if (tb->onTextBackgroundStyleSelected)
        tb->onTextBackgroundStyleSelected(TextAnnotation::BackgroundStyle::Rounded);
    const Color white {255, 255, 255, 255};
    tb->setTextBackgroundColor(white);
    if (tb->onTextBackgroundColorSelected)
        tb->onTextBackgroundColorSelected(white);
    const Color blue {0, 122, 255, 255};
    tb->setTextBorderColor(blue);
    if (tb->onTextBorderColorSelected)
        tb->onTextBorderColorSelected(blue);

    // Custom font size via the native Custom Font Size dialog.
    tb->openCustomFontSizeDialog();
    ASSERT_TRUE(tb->hasFontSizeDialog());
    ASSERT_NE(tb->fontSizeDialogWindow(), nullptr);
    TestInput::presentFrame(*tb->fontSizeDialogWindow());
    TestInput::setKeyboardFocus(*tb->fontSizeDialogWindow(), true);
    TestInput::typeText(*tb->fontSizeDialogWindow(), "27");
    TestInput::typeKey(*tb->fontSizeDialogWindow(), key::Return);
    waitFor(cutefish::ui::Application::instance()->loop(), [&] { return !tb->hasFontSizeDialog(); }, 1000ms);
    waitFor(cutefish::ui::Application::instance()->loop(), [] { return false; }, 20ms);
    EXPECT_DOUBLE_EQ(tb->fontSize(), 27.0);
    EXPECT_DOUBLE_EQ(view->fontSize(), 27.0);

    // Commit live text box via Ctrl+Return.
    TestInput::presentFrame(win.window());
    TestInput::setKeyboardFocus(win.window(), true);
    TestInput::typeKey(win.window(), key::Return, ControlModifier);
    EXPECT_FALSE(view->isEditingText());
    ASSERT_EQ(win.pdfPage()->annotations().all().size(), 1u);

    const auto* savedNote = std::get_if<TextAnnotation>(&win.pdfPage()->annotations().all()[0].payload);
    ASSERT_NE(savedNote, nullptr);
    EXPECT_EQ(savedNote->text, "\xE2\x80\xA2 First item\n\xE2\x80\xA2 Second item\nThird plain line");
    EXPECT_DOUBLE_EQ(savedNote->fontSize, 27.0);
    EXPECT_TRUE(savedNote->bold);
    EXPECT_EQ(savedNote->backgroundStyle, TextAnnotation::BackgroundStyle::Rounded);
    EXPECT_EQ(savedNote->backgroundColor.r, 255);
    EXPECT_EQ(savedNote->borderColor.b, 255);

    // Test numbered (123), alphabetical (abc), and Roman (i, ii, iii) lists in live textbox.
    const PointF pagePt2 = view->mapToWindow(view->viewPoint(0, {40, 120}));
    tb->setTool(AnnotationTool::Text);
    view->setTool(AnnotationTool::Text);
    tb->setListStyle(TextAnnotation::ListStyle::Decimal);
    if (tb->onListStyleSelected)
        tb->onListStyleSelected(TextAnnotation::ListStyle::Decimal);
    TestInput::click(win.window(), pagePt2);
    ASSERT_TRUE(view->isEditingText());
    EXPECT_EQ(view->liveText(), "1. ");
    TestInput::typeText(win.window(), "One");
    TestInput::typeKey(win.window(), key::Return);
    EXPECT_EQ(view->liveText(), "1. One\n2. ");
    TestInput::typeText(win.window(), "Two");
    // Switch live box to LowerAlpha (a, b, c) and LowerRoman (i, ii, iii).
    tb->setListStyle(TextAnnotation::ListStyle::LowerAlpha);
    if (tb->onListStyleSelected)
        tb->onListStyleSelected(TextAnnotation::ListStyle::LowerAlpha);
    EXPECT_EQ(view->liveText(), "a. One\nb. Two");
    TestInput::typeKey(win.window(), key::Return);
    EXPECT_EQ(view->liveText(), "a. One\nb. Two\nc. ");
    TestInput::typeText(win.window(), "Three");
    tb->setListStyle(TextAnnotation::ListStyle::LowerRoman);
    if (tb->onListStyleSelected)
        tb->onListStyleSelected(TextAnnotation::ListStyle::LowerRoman);
    EXPECT_EQ(view->liveText(), "i. One\nii. Two\niii. Three");
    TestInput::typeKey(win.window(), key::Return);
    EXPECT_EQ(view->liveText(), "i. One\nii. Two\niii. Three\niv. ");
    TestInput::typeKey(win.window(), key::Return); // exit empty iv.
    TestInput::typeKey(win.window(), key::Return, ControlModifier);
    ASSERT_EQ(win.pdfPage()->annotations().all().size(), 2u);

    // Test Solid Fill Triangle shape creation via MarkupToolbar.
    tb->setTool(AnnotationTool::Triangle);
    view->setTool(AnnotationTool::Triangle);
    tb->setColor(white);
    view->setStrokeColor(white);
    const RectF fillGeom = tb->shapeFillButton()->geometry();
    TestInput::click(win.window(), tb->shapeFillButton()->mapToWindow({fillGeom.width * 0.5, fillGeom.height * 0.5}));
    EXPECT_TRUE(view->shapeFilled());

    const PointF p1 = view->mapToWindow(view->viewPoint(0, {150, 20}));
    const PointF p2 = view->mapToWindow(view->viewPoint(0, {220, 70}));
    TestInput::movePointer(win.window(), p1);
    TestInput::press(win.window(), p1);
    TestInput::movePointer(win.window(), p2);
    TestInput::release(win.window(), p2);

    ASSERT_EQ(win.pdfPage()->annotations().all().size(), 3u);
    const auto* shape = std::get_if<ShapeAnnotation>(&win.pdfPage()->annotations().all()[2].payload);
    ASSERT_NE(shape, nullptr);
    EXPECT_EQ(shape->kind, ShapeAnnotation::Kind::Triangle);
    EXPECT_TRUE(shape->filled);
    EXPECT_EQ(shape->color.r, 255);
    EXPECT_EQ(shape->color.g, 255);
    EXPECT_EQ(shape->color.b, 255);
}

TEST(MarkupUiTest, ToolbarVisualStatesLightDarkAndNarrowWidth)
{
    TemporaryDir dir;
    const std::string pdfPath = writeFile(dir.filePath("sample.pdf"), simplePdf());

    PreviewSettings settings(dir.filePath("settings.conf"));
    ::Application app(settings);
    PreviewWindow win(app);
    win.show({pdfPath});
    ASSERT_TRUE(waitFor(cutefish::ui::Application::instance()->loop(),
                        [&] { return win.pdfPage() && win.pdfPage()->isReady(); }, 3000ms));

    win.toggleMarkup();
    ASSERT_TRUE(win.markupShown());
    MarkupToolbar* tb = win.pdfPage()->markupToolbar();
    tb->setTool(AnnotationTool::Text);
    tb->setColor(Color {255, 59, 48, 255});
    tb->setTextBackgroundStyle(TextAnnotation::BackgroundStyle::Solid);
    tb->setTextBackgroundColor(Color {255, 204, 0, 255});

    const int beforeMismatches = TestInput::layoutMismatches();
    TestInput::setVerifiesLayout(true);

    // 1. Dark mode at 900x600 with hover & keyboard focus.
    Theme::setCurrent(Theme::dark());
    TestInput::configure(win.window(), 900, 600, {.activated = true});
    TestInput::presentFrame(win.window());
    TestInput::setKeyboardFocus(win.window(), true);
    const PointF hoverPos = tb->shapeFillButton()->mapToWindow({10, 10});
    TestInput::movePointer(win.window(), hoverPos);
    tb->listButton()->setFocus(FocusReason::Keyboard);
    const Image darkFrame = TestInput::presentFrame(win.window());

    // 2. Light mode at 900x600.
    Theme::setCurrent(Theme::light());
    TestInput::movePointer(win.window(), hoverPos);
    const Image lightFrame = TestInput::presentFrame(win.window());

    // 3. Narrow minimum width (480x600): ensure zero clipping/overflow across all children.
    TestInput::configure(win.window(), 480, 600, {.activated = true});
    const Image narrowFrame = TestInput::presentFrame(win.window());
    const RectF tbLocal = tb->localRect();
    double prevRight = -1.0;
    std::vector<View*> childViews;
    for (const auto& child : tb->children()) {
        if (!child->isVisible())
            continue;
        const RectF g = child->geometry();
        EXPECT_GE(g.x, 0.0);
        EXPECT_LE(g.right(), tbLocal.width);
        EXPECT_GE(g.y, 0.0);
        EXPECT_LE(g.bottom(), tbLocal.height);
        childViews.push_back(child.get());
    }
    std::sort(childViews.begin(), childViews.end(),
              [](const View* a, const View* b) { return a->geometry().x < b->geometry().x; });
    for (const View* v : childViews) {
        const RectF r = v->geometry();
        EXPECT_GT(r.x, prevRight);
        prevRight = r.right();
    }

    // 4. Verify keyboard focus & activation on shape fill toggle, and disabled Undo/Redo focus gating.
    ASSERT_GE(childViews.size(), 2u);
    View* undoBtn = childViews[childViews.size() - 2];
    View* redoBtn = childViews[childViews.size() - 1];
    EXPECT_FALSE(undoBtn->acceptsFocus());
    EXPECT_FALSE(redoBtn->acceptsFocus());
    tb->setUndoRedoEnabled(true, true);
    EXPECT_TRUE(undoBtn->acceptsFocus());
    EXPECT_TRUE(redoBtn->acceptsFocus());
    tb->setUndoRedoEnabled(false, false);
    EXPECT_FALSE(undoBtn->acceptsFocus());
    EXPECT_FALSE(redoBtn->acceptsFocus());

    EXPECT_FALSE(win.pdfPage()->view()->shapeFilled());
    tb->shapeFillButton()->setFocus(FocusReason::Keyboard);
    EXPECT_TRUE(tb->shapeFillButton()->hasVisibleFocus());
    TestInput::typeKey(win.window(), key::Space);
    EXPECT_TRUE(win.pdfPage()->view()->shapeFilled());
    TestInput::typeKey(win.window(), key::Return);
    EXPECT_FALSE(win.pdfPage()->view()->shapeFilled());

    EXPECT_EQ(TestInput::layoutMismatches(), beforeMismatches);
    TestInput::setVerifiesLayout(false);

    if (const char* snapDir = std::getenv("PREVIEW_MARKUP_SNAPSHOT_DIR")) {
        std::filesystem::create_directories(snapDir);
        darkFrame.savePng(std::string(snapDir) + "/toolbar_dark.png");
        lightFrame.savePng(std::string(snapDir) + "/toolbar_light.png");
        narrowFrame.savePng(std::string(snapDir) + "/toolbar_narrow.png");
    }
    Theme::setCurrent(Theme::light());
}

TEST(MarkupUiTest, StrokeWidthSingleCheckAndFontSizeNotBold)
{
    TemporaryDir dir;
    const std::string pdfPath = writeFile(dir.filePath("sample.pdf"), simplePdf());

    PreviewSettings settings(dir.filePath("settings.conf"));
    ::Application app(settings);
    PreviewWindow win(app);
    win.show({pdfPath});
    ASSERT_TRUE(waitFor(cutefish::ui::Application::instance()->loop(),
                        [&] { return win.pdfPage() && win.pdfPage()->isReady(); }, 3000ms));

    win.toggleMarkup();
    ASSERT_TRUE(win.markupShown());
    MarkupToolbar* tb = win.pdfPage()->markupToolbar();
    ASSERT_NE(tb->widthButton(), nullptr);
    ASSERT_NE(tb->fontSizeButton(), nullptr);

    Theme::setCurrent(Theme::dark());
    TestInput::configure(win.window(), 900, 600, {.activated = true});
    TestInput::presentFrame(win.window());

    auto countCheckMarks = [](const View* root) {
        int count = 0;
        std::vector<const View*> stack {root};
        while (!stack.empty()) {
            const View* v = stack.back();
            stack.pop_back();
            if (!v || !v->isVisible())
                continue;
            const RectF g = v->geometry();
            if (std::abs(g.width - 12.0) < 0.1 && std::abs(g.height - 12.0) < 0.1)
                ++count;
            for (const auto& ch : v->children())
                stack.push_back(ch.get());
        }
        return count;
    };

    const PointF widthPos = tb->widthButton()->mapToWindow({10, 10});
    for (const double w : {3.0, 2.0, 2.5, 4.0, 7.0}) {
        tb->setStrokeWidth(w);
        TestInput::click(win.window(), widthPos);
        ASSERT_NE(tb->activeMenu(), nullptr);
        ASSERT_NE(tb->activeMenu()->window(), nullptr);
        TestInput::presentFrame(*tb->activeMenu()->window());
        EXPECT_EQ(countCheckMarks(tb->activeMenu()->window()->contentView()), 1) << "strokeWidth=" << w;
        tb->activeMenu()->close();
    }

    auto countBrightTextPixels = [&](const Image& img) {
        const PointF topLeft = tb->fontSizeButton()->mapToWindow({0, 0});
        const RectF g = tb->fontSizeButton()->geometry();
        const int x0 = std::max(0, static_cast<int>(std::floor(topLeft.x)) + 4);
        const int x1 = std::min(img.width(), static_cast<int>(std::ceil(topLeft.x + g.width)) - 10);
        const int y0 = std::max(0, static_cast<int>(std::floor(topLeft.y)) + 4);
        const int y1 = std::min(img.height(), static_cast<int>(std::ceil(topLeft.y + g.height)) - 4);
        int lit = 0;
        for (int y = y0; y < y1; ++y) {
            const uint32_t* row = img.bits() + y * img.width();
            for (int x = x0; x < x1; ++x) {
                const uint32_t px = row[x];
                const int r = (px >> 16) & 0xff;
                const int gr = (px >> 8) & 0xff;
                const int b = px & 0xff;
                if (r > 190 && gr > 190 && b > 190)
                    ++lit;
            }
        }
        return lit;
    };

    const PointF fontPos = tb->fontSizeButton()->mapToWindow({10, 10});
    TestInput::movePointer(win.window(), fontPos);
    const Image hoveredFrame = TestInput::presentFrame(win.window());
    const int hoveredLit = countBrightTextPixels(hoveredFrame);

    TestInput::click(win.window(), fontPos);
    ASSERT_NE(tb->activeMenu(), nullptr);
    const Image openFrame = TestInput::presentFrame(win.window());
    const int openLit = countBrightTextPixels(openFrame);
    EXPECT_LE(std::abs(openLit - hoveredLit), 2);
    tb->activeMenu()->close();

    Theme::setCurrent(Theme::light());
}

TEST(MarkupCoreTest, PdfWriterHandlesXRefStreamPredictorHybridXRefStmAndObjStm)
{
    auto deflateBytes = [](const std::string& input) {
        z_stream strm {};
        EXPECT_EQ(deflateInit(&strm, Z_DEFAULT_COMPRESSION), Z_OK);
        strm.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(input.data()));
        strm.avail_in = uInt(input.size());
        std::string out;
        char buf[4096];
        int ret = Z_OK;
        do {
            strm.next_out = reinterpret_cast<Bytef*>(buf);
            strm.avail_out = sizeof(buf);
            ret = deflate(&strm, Z_FINISH);
            out.append(buf, sizeof(buf) - strm.avail_out);
        } while (ret != Z_STREAM_END);
        deflateEnd(&strm);
        return out;
    };

    auto encodePngUp = [](const std::string& rows, size_t cols) {
        std::string out;
        std::vector<uint8_t> prev(cols, 0);
        for (size_t off = 0; off < rows.size(); off += cols) {
            out.push_back(char(2)); // PNG Up predictor
            for (size_t i = 0; i < cols; ++i) {
                const uint8_t cur = static_cast<uint8_t>(rows[off + i]);
                out.push_back(char(uint8_t(cur - prev[i])));
                prev[i] = cur;
            }
        }
        return out;
    };

    // Build ObjStm containing:
    //  obj 1 (idx 0): Catalog with nested dict containing ">>" in a string & empty name "/"
    //  obj 2 (idx 1): Pages with indirect Kids [ 3 0 R ] -> obj 6
    //  obj 3 (idx 2): Page
    const std::string obj1 = "<< /Type /Catalog /PieceInfo << /App << /Tag (keep >> intact) >> >> /Empty / /Pages 2 0 R >>";
    const std::string obj2 = "<< /Type /Pages /Kids 6 0 R /Count 1 >>";
    const std::string obj3 = "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 200] /Resources << >> /Contents 4 0 R >>";
    const std::string stmBody = obj1 + " " + obj2 + " " + obj3;
    const size_t o1 = 0;
    const size_t o2 = obj1.size() + 1;
    const size_t o3 = o2 + obj2.size() + 1;
    const std::string header = "1 " + std::to_string(o1) + " 2 " + std::to_string(o2) + " 3 " + std::to_string(o3) + " ";
    const std::string objStmRaw = header + stmBody;
    const std::string objStmComp = deflateBytes(objStmRaw);

    // Build PDF 1.5 with PNG-Up predicted XRef stream and indirect /Length for ObjStm.
    auto buildPredictedXRefPdf = [&]() {
        std::string pdf = "%PDF-1.5\n";
        std::vector<size_t> off(9, 0);
        off[4] = pdf.size();
        pdf += "4 0 obj\n<< /Length 0 >>\nstream\n\nendstream\nendobj\n";
        off[6] = pdf.size();
        pdf += "6 0 obj\n[ 3 0 R ]\nendobj\n";
        off[7] = pdf.size();
        pdf += "7 0 obj\n" + std::to_string(objStmComp.size()) + "\nendobj\n";
        off[5] = pdf.size();
        pdf += "5 0 obj\n<< /Type /ObjStm /N 3 /First " + std::to_string(header.size())
               + " /Filter /FlateDecode /Length 7 0 R >>\nstream\n" + objStmComp + "\nendstream\nendobj\n";

        off[8] = pdf.size();
        auto row5 = [](uint8_t t, uint32_t f1, uint8_t f2) {
            std::string r;
            r.push_back(char(t));
            r.push_back(char((f1 >> 16) & 0xff));
            r.push_back(char((f1 >> 8) & 0xff));
            r.push_back(char(f1 & 0xff));
            r.push_back(char(f2));
            return r;
        };
        std::string rows;
        rows += row5(0, 0, 255);      // 0: free
        rows += row5(2, 5, 0);        // 1: Catalog in ObjStm 5 idx 0
        rows += row5(2, 5, 1);        // 2: Pages in ObjStm 5 idx 1
        rows += row5(2, 5, 2);        // 3: Page in ObjStm 5 idx 2
        rows += row5(1, uint32_t(off[4]), 0);
        rows += row5(1, uint32_t(off[5]), 0);
        rows += row5(1, uint32_t(off[6]), 0);
        rows += row5(1, uint32_t(off[7]), 0);
        rows += row5(1, uint32_t(off[8]), 0);
        const std::string compXref = deflateBytes(encodePngUp(rows, 5));
        pdf += "8 0 obj\n<< /Type /XRef /Size 9 /W [1 3 1] /Root 1 0 R /Filter /FlateDecode "
               "/DecodeParms << /Columns 5 /Predictor 12 >> /Length "
               + std::to_string(compXref.size()) + " >>\nstream\n" + compXref
               + "\nendstream\nendobj\nstartxref\n" + std::to_string(off[8]) + "\n%%EOF\n";
        return pdf;
    };

    // Build Hybrid XRef PDF (classic xref with 'f' stubs for objects 1..3 + /XRefStm).
    auto buildHybridPdf = [&]() {
        std::string pdf = "%PDF-1.5\n";
        std::vector<size_t> off(9, 0);
        off[4] = pdf.size();
        pdf += "4 0 obj\n<< /Length 0 >>\nstream\n\nendstream\nendobj\n";
        off[6] = pdf.size();
        pdf += "6 0 obj\n[ 3 0 R ]\nendobj\n";
        off[7] = pdf.size();
        pdf += "7 0 obj\n" + std::to_string(objStmComp.size()) + "\nendobj\n";
        off[5] = pdf.size();
        pdf += "5 0 obj\n<< /Type /ObjStm /N 3 /First " + std::to_string(header.size())
               + " /Filter /FlateDecode /Length 7 0 R >>\nstream\n" + objStmComp + "\nendstream\nendobj\n";

        off[8] = pdf.size();
        auto row5 = [](uint8_t t, uint32_t f1, uint8_t f2) {
            std::string r;
            r.push_back(char(t));
            r.push_back(char((f1 >> 16) & 0xff));
            r.push_back(char((f1 >> 8) & 0xff));
            r.push_back(char(f1 & 0xff));
            r.push_back(char(f2));
            return r;
        };
        std::string xstmRows;
        xstmRows += row5(2, 5, 0);
        xstmRows += row5(2, 5, 1);
        xstmRows += row5(2, 5, 2);
        const std::string compXstm = deflateBytes(xstmRows);
        pdf += "8 0 obj\n<< /Type /XRef /Size 9 /Index [1 3] /W [1 3 1] /Filter /FlateDecode /Length "
               + std::to_string(compXstm.size()) + " >>\nstream\n" + compXstm + "\nendstream\nendobj\n";

        const size_t xrefOff = pdf.size();
        auto entry = [](size_t o, int gen, char kind) {
            char buf[32];
            std::snprintf(buf, sizeof(buf), "%010zu %05d %c \n", o, gen, kind);
            return std::string(buf);
        };
        pdf += "xref\n0 9\n";
        pdf += entry(0, 65535, 'f');
        pdf += entry(0, 65535, 'f'); // hybrid placeholder for compressed obj 1
        pdf += entry(0, 65535, 'f'); // hybrid placeholder for compressed obj 2
        pdf += entry(0, 65535, 'f'); // hybrid placeholder for compressed obj 3
        pdf += entry(off[4], 0, 'n');
        pdf += entry(off[5], 0, 'n');
        pdf += entry(off[6], 0, 'n');
        pdf += entry(off[7], 0, 'n');
        pdf += entry(off[8], 0, 'n');
        pdf += "trailer\n<< /Size 9 /Root 1 0 R /XRefStm " + std::to_string(off[8]) + " >>\nstartxref\n"
               + std::to_string(xrefOff) + "\n%%EOF\n";
        return pdf;
    };

    TemporaryDir dir;
    for (const auto& [name, bytes] : {std::pair {"predicted.pdf", buildPredictedXRefPdf()},
                                      std::pair {"hybrid.pdf", buildHybridPdf()}}) {
        const std::string inPath = writeFile(dir.filePath(name), bytes);
        const std::string outPath = dir.filePath(std::string("saved_") + name);

        PdfAnnotations anns;
        ShapeAnnotation box;
        box.kind = ShapeAnnotation::Kind::Rectangle;
        box.start = {20, 20};
        box.end = {120, 120};
        box.color = Color {0, 122, 255, 255};
        box.filled = true;
        anns.add(0, box);

        std::string err;
        ASSERT_TRUE(PdfWriter::save(inPath, outPath, anns, &err)) << name << ": " << err;

        // Verify PDFium opens and renders the saved blue rectangle, AND a second incremental save works.
        auto opened = cutefish::pdf::Document::open(outPath);
        ASSERT_EQ(opened.status, cutefish::pdf::Document::Status::Opened) << name;
        const auto bmp = opened.document->render(0, 1.0, {0, 0, 200, 200});
        ASSERT_FALSE(bmp.isNull()) << name;
        const uint32_t centerPx = bmp.pixels[70u * 200u + 70u];
        EXPECT_GT(centerPx & 0xff, 200u) << name;
        EXPECT_LT((centerPx >> 16) & 0xff, 40u) << name;

        const std::string outPath2 = dir.filePath(std::string("saved2_") + name);
        ASSERT_TRUE(PdfWriter::save(outPath, outPath2, anns, &err)) << name << " second save: " << err;
    }
}
