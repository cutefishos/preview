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
#include "ui/image.h"
#include "ui/keys.h"
#include "ui/test_input.h"
#include "ui/window.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <string>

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
