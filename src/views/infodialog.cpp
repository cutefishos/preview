// SPDX-FileCopyrightText: 2026 Reion Wong <reionwong@gmail.com>
// SPDX-License-Identifier: BSD-3-Clause

#include "infodialog.h"

#include "base/i18n.h"
#include "ui/cell_layout.h"
#include "ui/color_provider.h"
#include "ui/dialog_window.h"
#include "ui/keys.h"
#include "ui/label.h"
#include "ui/painter.h"
#include "ui/theme.h"
#include "ui/window.h"

#include <algorithm>
#include <cmath>

using namespace cutefish;
using cutefish::i18n::tr;
using ui::rounding::centeredStart;

static constexpr double kRowHeight = 40;

class InfoDialog::Card : public ui::View
{
public:
    double heightForWidth(double) const override { return kRowHeight * double(children().size()); }
    ui::SizeF sizeHint() const override { return {0, heightForWidth(0)}; }

protected:
    void layout() override
    {
        double y = 0;
        for (const auto& child : children()) {
            child->setGeometry({0, y, geometry().width, kRowHeight});
            y += kRowHeight;
        }
    }

    void paint(ui::Painter& painter) override
    {
        const ui::Theme& theme = ui::Theme::current();
        const ui::Corners corners = theme.continuousCorners ? ui::Corners::Continuous : ui::Corners::Circular;
        painter.drawRoundedRect(localRect(), {theme.bigRadius, 0, corners}, theme.secondBackground);
        for (size_t i = 0; i + 1 < children().size(); ++i) {
            const ui::RectF row = children()[i]->geometry();
            const double line = 1 / painter.scale();
            painter.drawRoundedRect({16, row.y + row.height - line, row.width - 32, line},
                                    {0, 0, ui::Corners::Circular}, ui::color(ui::ColorId::Separator));
        }
    }
};

class InfoDialog::Row : public ui::View
{
public:
    Row(std::string key, std::string value)
        : m_key(addChild<ui::Label>(std::move(key)))
        , m_value(addChild<ui::Label>(std::move(value)))
    {
        m_key->setElide(ui::Label::Elide::Right);
        m_value->setColor(ui::ColorId::DisabledText);
        m_value->setElide(ui::Label::Elide::Middle);
        m_value->setTextAlignment(ui::Label::TextAlignment::Right);
    }

protected:
    void layout() override
    {
        const double width = geometry().width;
        const double height = geometry().height;
        const ui::SizeF keySize = m_key->sizeHint();
        const double keyWidth = std::min(std::ceil(keySize.width), std::round(width * 0.38));
        m_key->setGeometry({16, centeredStart(height, keySize.height), keyWidth, keySize.height});
        const ui::SizeF valSize = m_value->sizeHint();
        const double valX = 16 + keyWidth + 12;
        m_value->setGeometry({valX, centeredStart(height, valSize.height),
                              std::max(0.0, width - valX - 16), valSize.height});
    }

private:
    ui::Label* m_key;
    ui::Label* m_value;
};

InfoDialog::InfoDialog(ui::Window* parent)
    : m_parent(parent)
{
}

InfoDialog::~InfoDialog() = default;

void InfoDialog::setEntries(std::vector<Entry> entries)
{
    m_entries = std::move(entries);
    if (!m_dialog || !m_dialog->window())
        return;
    auto* body = m_dialog->setContent<ui::ColumnLayout>();
    body->setPadding({0, 4, 0, 4});
    auto* card = body->addChild<Card>();
    card->setLayoutHints({.fillWidth = true});
    for (const auto& [k, v] : m_entries)
        card->addChild<Row>(k, v);
}

void InfoDialog::show()
{
    if (!m_dialog || !m_dialog->window()) {
        m_dialog = std::make_unique<ui::DialogWindow>(m_parent, tr("Information"), 380);
        m_dialog->window()->setBackgroundColor(ui::ColorId::Background);
        m_dialog->window()->addShortcut(ui::NoModifier, ui::key::Escape, [this] { m_dialog->close(); });
    }
    setEntries(m_entries);
    m_dialog->show();
}

void InfoDialog::close()
{
    if (m_dialog)
        m_dialog->close();
}

bool InfoDialog::isOpen() const
{
    return m_dialog && m_dialog->window() != nullptr;
}
