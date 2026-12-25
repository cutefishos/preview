// SPDX-FileCopyrightText: 2026 Reion Wong <reionwong@gmail.com>
// SPDX-License-Identifier: BSD-3-Clause

#pragma once

#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace cutefish::ui {
class DialogWindow;
class Window;
}

// Native Cutefish Inspector dialog showing non-redundant metadata for the
// current PDF or image using DialogWindow and rounded key/value cards.
class InfoDialog
{
public:
    using Entry = std::pair<std::string, std::string>;

    explicit InfoDialog(cutefish::ui::Window* parent);
    ~InfoDialog();

    InfoDialog(const InfoDialog&) = delete;
    InfoDialog& operator=(const InfoDialog&) = delete;

    void setEntries(std::vector<Entry> entries);
    void show();
    void close();
    bool isOpen() const;

private:
    class Card;
    class Row;

    cutefish::ui::Window* m_parent;
    std::unique_ptr<cutefish::ui::DialogWindow> m_dialog;
    std::vector<Entry> m_entries;
};
