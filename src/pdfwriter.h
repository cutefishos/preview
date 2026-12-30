// SPDX-FileCopyrightText: 2026 Reion Wong <reionwong@gmail.com>
// SPDX-License-Identifier: BSD-3-Clause

#pragma once

#include "pdfannotations.h"

#include <string>

// Writes a PDF with `annotations` overlaid onto its pages via an incremental
// update, preserving the original PDF structure, outline, links, and text.
class PdfWriter
{
public:
    // Reads `sourcePath`, applies `annotations`, and atomically writes to `destPath`.
    static bool save(const std::string& sourcePath, const std::string& destPath,
                     const PdfAnnotations& annotations, std::string* errorMessage = nullptr);

    // Applies `annotations` to in-memory `sourceBytes` and atomically writes to `destPath`.
    static bool saveBytes(const std::string& sourceBytes, const std::string& destPath,
                          const PdfAnnotations& annotations, std::string* errorMessage = nullptr);
};
