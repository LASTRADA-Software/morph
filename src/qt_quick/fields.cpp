// SPDX-License-Identifier: Apache-2.0

#include <QAccessible>
#include <QPointer>
#include <QQmlContext>
#include <QQmlProperty>
#include <QQuickItem>
#include <QQuickTextDocument>
#include <QRegularExpression>
#include <QStringList>
#include <QTextDocument>
#include <QUrl>
#include <QVariantList>
#include <QVariantMap>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <morph/ui/date_pattern.hpp>
#include <morph/ui/hex_color.hpp>
#include <morph/ui/text_cursor.hpp>
#include <stdexcept>
#include <utility>

#include "qt_quick/kinds.hpp"
#include "qt_quick/relay.hpp"

namespace morph::qt_quick::detail {

namespace {

/// A relay handler that hands the payload's text to @p handler.
std::function<void(QVariant const&)> textHandler(std::function<void(std::string)> handler) {
    return [handler = std::move(handler)](QVariant const& payload) {
        if (handler) {
            handler(toUtf8(payload.toString()));
        }
    };
}

/// Declares the option a drop-down shows as the value of its display child, the style's text field: a ComboBox node
/// has no value of its own, and Qt Quick Controls declares that child only while the platform's accessibility is on,
/// which on some platforms it never is. Set from C++ because QML can write an attached property only on the item
/// that declares it. A style sets its content item once, when the combo box is made.
void exposeShownOption(QObject const* comboBox) {
    auto* const shown = comboBox != nullptr ? comboBox->property("contentItem").value<QQuickItem*>() : nullptr;
    if (shown == nullptr) {
        return;
    }
    QQmlProperty const role{shown, QStringLiteral("Accessible.role"), qmlContext(shown)};
    if (role.isValid()) {
        static_cast<void>(role.write(static_cast<int>(QAccessible::EditableText)));
    }
}

}  // namespace

// ── Text ──────────────────────────────────────────────────────────────────

TextImpl::TextImpl(Context& context, ui::ContainerWidget* parent)
    : FieldItemWidget{context, QStringLiteral("MorphText"), parent} {}

void TextImpl::setText(std::string_view text) {
    write("runs", QVariantList{});
    write("text", toQString(text));
}

void TextImpl::setDescription(std::string_view description) {
    static_cast<void>(description);
    throw std::logic_error{"morph::qt_quick: a text is not described"};
}

void TextImpl::setCaptionHint(std::string_view hint) {
    static_cast<void>(hint);
    throw std::logic_error{"morph::qt_quick: a text has no caption to hint after"};
}

void TextImpl::setSpans(std::vector<ui::TextSpan> const& spans) {
    write("text", toQString(ui::spansText(spans)));
    write("runs", runsOf(spans));
}

QVariantList runsOf(std::vector<ui::TextSpan> const& spans) {
    QVariantList runs;
    for (ui::TextSpan const& span : spans) {
        runs.append(QVariantMap{{QStringLiteral("text"), toQString(span.text).toHtmlEscaped()},
                                {QStringLiteral("strong"), span.strong},
                                {QStringLiteral("mono"), span.mono},
                                {QStringLiteral("tone"), static_cast<int>(span.tone)},
                                {QStringLiteral("action"), span.action}});
    }
    return runs;
}

void TextImpl::setRole(ui::TextRole role) { write("role", static_cast<int>(role)); }

void TextImpl::setAlign(ui::TextAlign align) {
    Qt::AlignmentFlag flag = Qt::AlignLeft;
    if (align == ui::TextAlign::End) {
        flag = Qt::AlignRight;
    } else if (align == ui::TextAlign::Center) {
        flag = Qt::AlignHCenter;
    }
    write("ownAlign", true);
    write("textAlign", static_cast<int>(flag));
}

std::string TextImpl::shownText() const { return toUtf8(read("text").toString()); }

// ── TextInput ─────────────────────────────────────────────────────────────

namespace {

QVariantMap textInputProperties(ui::TextInputMode mode) {
    QVariantMap properties;
    if (mode == ui::TextInputMode::Password) {
        properties.insert(QStringLiteral("password"), true);
    }
    return properties;
}

}  // namespace

TextInputImpl::TextInputImpl(Context& context, ui::ContainerWidget* parent, ui::TextInputMode mode)
    : FieldItemWidget{
          context,
          mode == ui::TextInputMode::Multiline ? QStringLiteral("MorphTextArea") : QStringLiteral("MorphTextInput"),
          parent, textInputProperties(mode)},
      _multiline{mode == ui::TextInputMode::Multiline} {}

void TextInputImpl::setText(std::string_view text) {
    QString const next = toQString(text);
    QObject* const control = part("control");
    // Read as it is reported: a multiline control's own text gives a no-break space as a plain one.
    if (control == nullptr || reportedText(control->property("text")) == next) {
        return;
    }
    if (_multiline) {
        call("assign", next);
    } else {
        control->setProperty("text", next);
    }
    // What the application put there is not the user's to commit as the focus leaves.
    write("edited", false);
}

void TextInputImpl::setPlaceholder(std::string_view placeholder) { write("placeholder", toQString(placeholder)); }

// MorphTextArea declares neither property; the mount never asks a multiline input for them.
void TextInputImpl::setUnit(std::string_view unit) {
    if (_multiline) {
        throw std::logic_error{"morph::qt_quick: a multiline text input shows no unit"};
    }
    write("unit", toQString(unit));
}

// MorphTextArea declares no prefix.
void TextInputImpl::setPrefix(std::string_view prefix) {
    if (_multiline) {
        throw std::logic_error{"morph::qt_quick: a multiline text input shows no prefix"};
    }
    write("prefix", toQString(prefix));
}

// MorphTextInput's and MorphTextArea's `mono`.
void TextInputImpl::setMono(bool mono) { write("mono", mono); }

// MorphTextArea's `wrap`; a single-line input has no lines to wrap.
void TextInputImpl::setWrap(bool wrap) {
    if (!_multiline) {
        throw std::logic_error{"morph::qt_quick: a single-line text input has no lines to wrap"};
    }
    write("wrap", wrap);
}

// MorphTextInput's `textAlign`; an end-aligned field also draws its digits at one width each.
void TextInputImpl::setAlign(ui::Align align) {
    if (_multiline) {
        throw std::logic_error{"morph::qt_quick: a multiline text input's text starts at the leading edge"};
    }
    Qt::AlignmentFlag textAlign = Qt::AlignLeft;
    if (align == ui::Align::End) {
        textAlign = Qt::AlignRight;
    } else if (align == ui::Align::Center) {
        textAlign = Qt::AlignHCenter;
    }
    write("textAlign", static_cast<int>(textAlign));
    write("tabularFigures", align == ui::Align::End);
}

void TextInputImpl::setDecimals(int decimals) {
    if (_multiline) {
        throw std::logic_error{"morph::qt_quick: a multiline text input takes no places"};
    }
    write("decimals", decimals);
}

void TextInputImpl::setEmphasis(ui::InputEmphasis emphasis) {
    if (_multiline) {
        throw std::logic_error{"morph::qt_quick: a multiline text input takes no emphasis"};
    }
    write("prominent", emphasis == ui::InputEmphasis::Prominent);
}

void TextInputImpl::setIcon(std::string_view icon) {
    if (_multiline) {
        throw std::logic_error{"morph::qt_quick: a multiline text input shows no icon"};
    }
    context().checkIcon(icon);
    write("icon", toQString(icon));
}

QString TextInputImpl::reportedText(QVariant const& payload) const {
    QObject const* const control = _multiline ? part("control") : nullptr;
    auto* const document =
        control != nullptr ? control->property("textDocument").value<QQuickTextDocument*>() : nullptr;
    if (document == nullptr || document->textDocument() == nullptr) {
        return payload.toString();
    }
    // The raw text separates blocks and lines with Unicode's separators, where the plain text has line feeds.
    QString raw = document->textDocument()->toRawText();
    raw.replace(QChar::ParagraphSeparator, QLatin1Char('\n'));
    raw.replace(QChar::LineSeparator, QLatin1Char('\n'));
    return raw;
}

std::function<void(QVariant const&)> TextInputImpl::areaHandler(std::function<void(std::string)> handler) const {
    if (!_multiline) {
        return textHandler(std::move(handler));
    }
    return [this, handler = std::move(handler)](QVariant const& payload) {
        if (handler) {
            handler(toUtf8(reportedText(payload)));
        }
    };
}

void TextInputImpl::setOnChange(std::function<void(std::string)> onChange) {
    relay().on(QStringLiteral("change"), areaHandler(std::move(onChange)));
}

// The field reads `submits` to decide whether Enter stops at it; a multiline input, which never submits, declares no
// such property, so it is not written there.
void TextInputImpl::setOnSubmit(std::function<void(std::string)> onSubmit) {
    if (!_multiline) {
        write("submits", static_cast<bool>(onSubmit));
    }
    relay().on(QStringLiteral("submit"), textHandler(std::move(onSubmit)));
}

void TextInputImpl::setOnCommit(std::function<void(std::string)> onCommit) {
    relay().on(QStringLiteral("commit"), areaHandler(std::move(onCommit)));
}

std::string TextInputImpl::shownText() const {
    QObject const* const control = part("control");
    if (control == nullptr) {
        return {};
    }
    return toUtf8(reportedText(control->property("text")));
}

std::size_t TextInputImpl::cursor() const {
    QObject const* const control = part("control");
    if (control == nullptr) {
        return 0;
    }
    QString const text = reportedText(control->property("text"));
    qsizetype const position = std::clamp<qsizetype>(control->property("cursorPosition").toInt(), 0, text.size());
    return static_cast<std::size_t>(text.left(position).toUtf8().size());
}

void TextInputImpl::moveCursor(std::size_t position) const {
    QObject* const control = part("control");
    if (control == nullptr) {
        return;
    }
    QByteArray const bytes = reportedText(control->property("text")).toUtf8();
    auto const clamped = static_cast<qsizetype>(ui::snapToCodePointStart(
        std::string_view{bytes.constData(), static_cast<std::size_t>(bytes.size())}, position));
    control->setProperty("cursorPosition", static_cast<int>(QString::fromUtf8(bytes.left(clamped)).size()));
}

// Only the multi-line area sits in a scrolling container with a cursor line of its own; a single line is as tall as
// the field.
void TextInputImpl::revealCursor() {
    if (_multiline) {
        call("revealCursor");
    }
}

// ── Checkbox ──────────────────────────────────────────────────────────────

CheckboxImpl::CheckboxImpl(Context& context, ui::ContainerWidget* parent)
    : FieldItemWidget{context, QStringLiteral("MorphCheckbox"), parent} {}

void CheckboxImpl::setLabel(std::string_view label) { write("label", toQString(label)); }

void CheckboxImpl::setChecked(bool checked) {
    QObject* const control = part("control");
    if (control != nullptr && control->property("checked").toBool() != checked) {
        control->setProperty("checked", checked);
    }
}

void CheckboxImpl::setOnToggle(std::function<void(bool)> onToggle) {
    relay().on(QStringLiteral("toggle"), [onToggle = std::move(onToggle)](QVariant const& payload) {
        if (onToggle) {
            onToggle(payload.toBool());
        }
    });
}

std::string CheckboxImpl::shownText() const { return toUtf8(read("label").toString()); }

bool CheckboxImpl::checked() const {
    QObject const* const control = part("control");
    return control != nullptr && control->property("checked").toBool();
}

// ── Select ────────────────────────────────────────────────────────────────

SelectImpl::SelectImpl(Context& context, ui::ContainerWidget* parent, ui::SelectStyle style)
    : FieldItemWidget{context, QStringLiteral("MorphSelect"), parent,
                      QVariantMap{{QStringLiteral("radio"), style == ui::SelectStyle::Radio},
                                  {QStringLiteral("segmented"), style == ui::SelectStyle::Segmented}}},
      _style{style} {
    if (style == ui::SelectStyle::Dropdown) {
        exposeShownOption(part("control"));
    }
    relay().on(QStringLiteral("select"), [this](QVariant const& payload) {
        int const index = payload.toInt();
        if (index < 0 || static_cast<std::size_t>(index) >= options().size()) {
            return;
        }
        ui::Key key = options().at(static_cast<std::size_t>(index)).key;
        _list.setChosen({key});
        auto const handler = _onSelect;
        if (handler) {
            handler(std::move(key));
        }
    });
    relay().on(QStringLiteral("opening"), [this](QVariant const&) {
        bool const searched = _list.open() && _list.search() == ui::SelectSearch::Server;
        showList();
        auto const handler = _onSearch;
        if (searched && handler) {
            handler({});
        }
    });
    relay().on(QStringLiteral("search"), [this](QVariant const& payload) {
        if (!_list.setSearched(toUtf8(payload.toString()))) {
            return;
        }
        showList();
        auto const handler = _onSearch;
        if (_list.search() == ui::SelectSearch::Server && handler) {
            handler(_list.searched());
        }
    });
    relay().on(QStringLiteral("move"), [this](QVariant const& payload) {
        QVariantList const move = payload.toList();
        int const kind = move.value(0).toInt();
        if (kind >= 0 && kind <= static_cast<int>(ui::SelectMove::Last)) {
            _list.move(static_cast<ui::SelectMove>(kind),
                       static_cast<std::size_t>(std::max(1, move.value(1).toInt())));
            showChosen();
        }
    });
    relay().on(QStringLiteral("jump"), [this](QVariant const& payload) {
        _list.jump(toUtf8(payload.toString()));
        showChosen();
    });
    relay().on(QStringLiteral("pick"), [this](QVariant const& payload) { pick(payload.toInt()); });
}

void SelectImpl::pick(int row) {
    if (row < 0 || !_list.choose(static_cast<std::size_t>(row))) {
        return;
    }
    showChosen();
    if (_list.multiple()) {
        auto const handler = _onChosen;
        if (handler) {
            handler(_list.chosen());
        }
        return;
    }
    ui::Key key = _list.chosen().front();
    auto const handler = _onSelect;
    // Closed first, which gives the field the focus: what the handler focuses then keeps it.
    call("closeList");
    if (handler) {
        handler(std::move(key));
    }
}

void SelectImpl::showList() {
    if (_style != ui::SelectStyle::Dropdown || (!_list.rich() && !read("rich").toBool())) {
        return;
    }
    // The text in runs, those the search matches strong; none when it matches nothing.
    auto const runsOf = [](std::string const& text, std::vector<ui::TextMatch> const& matches) {
        QVariantList runs;
        auto const add = [&](std::size_t from, std::size_t size, bool strong) {
            if (size > 0) {
                runs.append(QVariantMap{{QStringLiteral("text"), toQString(text.substr(from, size)).toHtmlEscaped()},
                                        {QStringLiteral("strong"), strong},
                                        {QStringLiteral("mono"), false},
                                        {QStringLiteral("action"), false},
                                        {QStringLiteral("tone"), 0}});
            }
        };
        std::size_t done = 0;
        for (ui::TextMatch const& match : matches) {
            add(done, match.begin - done, false);
            add(match.begin, match.size, true);
            done = match.begin + match.size;
        }
        if (!matches.empty()) {
            add(done, text.size() - done, false);
        }
        return runs;
    };
    QVariantList rows;
    rows.reserve(static_cast<qsizetype>(_list.rows().size()));
    for (std::size_t index = 0; index < _list.rows().size(); ++index) {
        ui::SelectRow const& row = _list.rows().at(index);
        ui::SelectOption const& option = options().at(row.option);
        rows.append(QVariantMap{{QStringLiteral("heading"), row.heading},
                                {QStringLiteral("label"), toQString(row.heading ? option.group : option.label)},
                                {QStringLiteral("labelRuns"), runsOf(option.label, row.labelMatches)},
                                {QStringLiteral("detail"), row.heading ? QString{} : toQString(option.detail)},
                                {QStringLiteral("detailRuns"), runsOf(option.detail, row.detailMatches)},
                                {QStringLiteral("count"), static_cast<int>(row.count)},
                                {QStringLiteral("spoken"), toQString(_list.spoken(index))}});
    }
    write("rows", rows);
    write("listed", static_cast<int>(_list.listed()));
    write("searched", _list.search() != ui::SelectSearch::None);
    write("multiple", _list.multiple());
    write("rich", true);
    showChosen();
}

void SelectImpl::showChosen() {
    if (!read("rich").toBool()) {
        return;
    }
    QVariantList places;
    places.reserve(static_cast<qsizetype>(_list.rows().size()));
    for (ui::SelectRow const& row : _list.rows()) {
        places.append(row.heading ? 0 : static_cast<int>(_list.placeOf(options().at(row.option).key)));
    }
    write("places", places);
    write("highlightedRow", _list.highlighted() ? static_cast<int>(*_list.highlighted()) : -1);
    write("shown", toQString(_list.shownText()));
}

void SelectImpl::setOptions(std::vector<ui::SelectOption> const& options) {
    if (options == _list.options()) {
        return;
    }
    // An open list's highlight stays on the option it is on, wherever that is in the new ones.
    std::optional<ui::Key> highlighted;
    bool const rich = read("rich").toBool();
    if (!rich && read("listOpen").toBool()) {
        int const place = read("highlightedOption").toInt();
        if (place >= 0 && static_cast<std::size_t>(place) < _list.options().size()) {
            highlighted = _list.options().at(static_cast<std::size_t>(place)).key;
        }
    }
    _list.setOptions(options);
    showList();
    if (rich) {
        return;
    }
    QStringList labels;
    labels.reserve(static_cast<qsizetype>(options.size()));
    for (ui::SelectOption const& option : options) {
        labels.append(toQString(option.label));
    }
    write("options", labels);
    // A new list resets what the control marks; the requested key is marked again wherever it now is.
    call("mark", -1);
    markRequested();
    if (highlighted) {
        auto const found = std::ranges::find(_list.options(), *highlighted, &ui::SelectOption::key);
        if (found != _list.options().end()) {
            call("highlight", static_cast<int>(std::distance(_list.options().begin(), found)));
        }
    }
}

void SelectImpl::setSelected(std::optional<ui::Key> const& key) {
    _list.setChosen(key ? std::vector{*key} : std::vector<ui::Key>{});
    markRequested();
    showChosen();
}

void SelectImpl::setSearch(ui::SelectSearch search) {
    _list.setSearch(search);
    showList();
}

void SelectImpl::setOnSearch(std::function<void(std::string)> onSearch) { _onSearch = std::move(onSearch); }

void SelectImpl::setChosenLabels(std::vector<std::string> const& labels) {
    _list.setChosenLabels(labels);
    showChosen();
}

void SelectImpl::setMultiple(bool multiple) {
    _list.setMultiple(multiple);
    showList();
}

void SelectImpl::setChosen(std::vector<ui::Key> const& keys) {
    _list.setChosen(keys);
    showChosen();
}

void SelectImpl::setOnChosen(std::function<void(std::vector<ui::Key>)> onChosen) { _onChosen = std::move(onChosen); }

void SelectImpl::markRequested() const {
    int index = -1;
    if (!_list.chosen().empty()) {
        auto const found = std::ranges::find(_list.options(), _list.chosen().front(), &ui::SelectOption::key);
        if (found != _list.options().end()) {
            index = static_cast<int>(std::distance(_list.options().begin(), found));
        }
    }
    if (marked() != index) {
        call("mark", index);
    }
}

void SelectImpl::setOnSelect(std::function<void(ui::Key)> onSelect) { _onSelect = std::move(onSelect); }

void SelectImpl::setOnOpen(ui::Action onOpen) {
    relay().on(QStringLiteral("open"), [onOpen = std::move(onOpen)](QVariant const&) {
        if (onOpen) {
            onOpen();
        }
    });
}

int SelectImpl::marked() const { return read("marked").toInt(); }

std::string SelectImpl::shownText() const {
    if (read("rich").toBool()) {
        return _list.shownText();
    }
    int const index = marked();
    if (index < 0 || static_cast<std::size_t>(index) >= options().size()) {
        return {};
    }
    return options().at(static_cast<std::size_t>(index)).label;
}

// ── DateTimeInput ─────────────────────────────────────────────────────────

QString formatDateTime(morph::time::DateTime const& instant, ui::DateMode mode, int offsetMinutes,
                       std::string_view pattern) {
    if (!pattern.empty()) {
        return toQString(ui::formatDate(pattern, instant + std::chrono::minutes{offsetMinutes}, offsetMinutes));
    }
    auto const local = instant.value + std::chrono::minutes{offsetMinutes};
    auto const day = std::chrono::floor<std::chrono::days>(local);
    std::chrono::year_month_day const date{day};
    QString text = QStringLiteral("%1-%2-%3")
                       .arg(static_cast<int>(date.year()), 4, 10, QLatin1Char('0'))
                       .arg(static_cast<unsigned>(date.month()), 2, 10, QLatin1Char('0'))
                       .arg(static_cast<unsigned>(date.day()), 2, 10, QLatin1Char('0'));
    if (mode == ui::DateMode::DateTime) {
        std::chrono::hh_mm_ss const clock{std::chrono::floor<std::chrono::minutes>(local - day)};
        text += QStringLiteral(" %1:%2")
                    .arg(clock.hours().count(), 2, 10, QLatin1Char('0'))
                    .arg(clock.minutes().count(), 2, 10, QLatin1Char('0'));
    }
    return text;
}

std::optional<morph::time::DateTime> parseDateTime(QString const& text, ui::DateMode mode, int offsetMinutes,
                                                   std::string_view pattern) {
    if (!pattern.empty()) {
        return ui::parseDate(pattern, toUtf8(text.trimmed()), offsetMinutes);
    }
    static QRegularExpression const dateOnly{QStringLiteral(R"(^\s*(\d{4})-(\d{2})-(\d{2})\s*$)")};
    static QRegularExpression const withTime{QStringLiteral(R"(^\s*(\d{4})-(\d{2})-(\d{2})[ T](\d{2}):(\d{2})\s*$)")};
    QRegularExpressionMatch const match = (mode == ui::DateMode::DateTime ? withTime : dateOnly).match(text);
    if (!match.hasMatch()) {
        return std::nullopt;
    }
    std::chrono::year_month_day const date{std::chrono::year{match.captured(1).toInt()},
                                           std::chrono::month{match.captured(2).toUInt()},
                                           std::chrono::day{match.captured(3).toUInt()}};
    if (!date.ok()) {
        return std::nullopt;
    }
    std::chrono::minutes timeOfDay{0};
    if (mode == ui::DateMode::DateTime) {
        int const hours = match.captured(4).toInt();
        int const minutes = match.captured(5).toInt();
        if (hours > 23 || minutes > 59) {
            return std::nullopt;
        }
        timeOfDay = std::chrono::hours{hours} + std::chrono::minutes{minutes};
    }
    return morph::time::DateTime{std::chrono::sys_days{date}, timeOfDay - std::chrono::minutes{offsetMinutes}};
}

DateTimeImpl::DateTimeImpl(Context& context, ui::ContainerWidget* parent, ui::DateMode mode, int offsetMinutes)
    : FieldItemWidget{context, QStringLiteral("MorphDateTimeInput"), parent,
                      QVariantMap{{QStringLiteral("withTime"), mode == ui::DateMode::DateTime},
                                  {QStringLiteral("offsetMinutes"), offsetMinutes}}},
      _mode{mode},
      _offsetMinutes{offsetMinutes} {
    relay().on(QStringLiteral("edit"), [this](QVariant const& payload) { reportTyped(payload.toString()); });
    relay().on(QStringLiteral("pick"), [this](QVariant const& payload) { picked(payload); });
}

void DateTimeImpl::reportTyped(QString const& typed) {
    QString const text = typed.trimmed();
    write("refusal", QString{});
    // The handlers are called through a copy: one may destroy this widget, and with it the stored handler.
    if (text.isEmpty()) {
        _shown.clear();
        if (auto const onChange = _onChange) {
            onChange(std::nullopt);
        }
        return;
    }
    std::optional<morph::time::DateTime> const parsed = parseDateTime(text, _mode, _offsetMinutes, _pattern);
    if (!parsed) {
        // Text that names no instant is not a request: the field shows its value again. Forced, because the
        // user's text may already read the same as the held value, and the held value stays for the next edit.
        show(_shown, true);
        write("refusal", QStringLiteral("Not a date: ") + text);
        tellUnreadable(true);
        return;
    }
    // Text put back as it was is no edit, nor is another writing of the same instant: the value held may be finer than
    // what the field shows of it.
    if (text == _shown || parsed == parseDateTime(_shown, _mode, _offsetMinutes, _pattern)) {
        show(_shown, true);
        tellUnreadable(false);
        return;
    }
    // With a pattern the instant is shown in it: `ui::parseDate` also reads ISO, and a pasted ISO date should not
    // stay ISO beside a field that shows its value in the pattern.
    _shown = _pattern.empty() ? text : formatDateTime(*parsed, _mode, _offsetMinutes, _pattern);
    show(_shown);
    if (auto const onChange = _onChange) {
        onChange(morph::time::Timestamp{*parsed});
    }
}

void DateTimeImpl::settleEdit(bool keep) {
    QObject const* const control = part("control");
    if (control == nullptr || !item()->property("edited").toBool()) {
        return;
    }
    QString const typed = control->property("text").toString();
    write("edited", false);
    if (keep) {
        reportTyped(typed);
    } else {
        show(_shown, true);
        tellUnreadable(false);
    }
}

void DateTimeImpl::startEdit(std::string_view text) {
    QObject* const control = part("control");
    if (control == nullptr) {
        return;
    }
    QString const typed = toQString(text);
    control->setProperty("text", typed);
    control->setProperty("cursorPosition", static_cast<int>(typed.size()));
    write("edited", true);
}

void DateTimeImpl::setPattern(std::string_view pattern) {
    // The text shown names an instant in the old pattern; it is shown again in the new one. Text that names none (a
    // half-typed edit) is left as it is.
    std::optional<morph::time::DateTime> const held =
        _shown.isEmpty() ? std::nullopt : parseDateTime(_shown, _mode, _offsetMinutes, _pattern);
    _pattern = std::string{pattern};
    write("pattern", toQString(pattern));
    if (held) {
        _shown = formatDateTime(*held, _mode, _offsetMinutes, _pattern);
        // Text being typed is left to the person typing it.
        if (!read("edited").toBool()) {
            show(_shown, true);
        }
    }
}

void DateTimeImpl::picked(QVariant const& day) {
    QVariantList const parts = day.toList();
    if (parts.size() != 3) {
        return;
    }
    std::chrono::year_month_day const date{std::chrono::year{parts.at(0).toInt()},
                                           std::chrono::month{parts.at(1).toUInt() + 1},
                                           std::chrono::day{parts.at(2).toUInt()}};
    if (!date.ok()) {
        return;
    }
    // The time of day the field holds, in the display zone; midnight for an empty or unreadable field.
    std::chrono::milliseconds timeOfDay{0};
    if (_mode == ui::DateMode::DateTime) {
        if (auto const held = parseDateTime(_shown, _mode, _offsetMinutes, _pattern)) {
            auto const local = held->value + std::chrono::minutes{_offsetMinutes};
            timeOfDay =
                std::chrono::floor<std::chrono::milliseconds>(local - std::chrono::floor<std::chrono::days>(local));
        }
    }
    morph::time::DateTime const instant{std::chrono::sys_days{date}, timeOfDay - std::chrono::minutes{_offsetMinutes}};
    QString const text = formatDateTime(instant, _mode, _offsetMinutes, _pattern);
    _shown = text;
    show(text, true);
    if (auto const onChange = _onChange) {
        onChange(morph::time::Timestamp{instant});
    }
}

void DateTimeImpl::show(QString const& text, bool force) const {
    QObject* const control = part("control");
    if (control != nullptr && (force || control->property("text").toString() != text)) {
        control->setProperty("text", text);
    }
    // A JavaScript null, not an empty QVariant: QML reads that as undefined, which the calendar's null checks let
    // through.
    QVariant chosen = QVariant::fromValue(nullptr);
    if (auto const instant = text.isEmpty() ? std::nullopt : parseDateTime(text, _mode, _offsetMinutes, _pattern)) {
        std::chrono::year_month_day const date{
            std::chrono::floor<std::chrono::days>(instant->value + std::chrono::minutes{_offsetMinutes})};
        chosen = QVariantMap{{QStringLiteral("year"), static_cast<int>(date.year())},
                             {QStringLiteral("month"), static_cast<int>(static_cast<unsigned>(date.month())) - 1},
                             {QStringLiteral("day"), static_cast<int>(static_cast<unsigned>(date.day()))}};
    }
    write("chosen", chosen);
    if (force) {
        write("refusal", QString{});
    }
}

void DateTimeImpl::setValue(std::optional<morph::time::Timestamp> const& value) {
    QString text;
    if (value && value->value) {
        text = formatDateTime(*value->value, _mode, _offsetMinutes, _pattern);
    }
    _shown = text;
    show(text);
    // The text is the application's now, not an edit: leaving the field must not report it back as one, cut to the
    // field's precision.
    write("edited", false);
    write("refusal", QString{});
}

void DateTimeImpl::setOnChange(std::function<void(std::optional<morph::time::Timestamp>)> onChange) {
    _onChange = std::move(onChange);
}

std::string DateTimeImpl::shownText() const {
    QObject const* const control = part("control");
    if (control == nullptr) {
        return {};
    }
    return toUtf8(control->property("text").toString());
}

// ── Slider ────────────────────────────────────────────────────────────────

SliderImpl::SliderImpl(Context& context, ui::ContainerWidget* parent)
    : FieldItemWidget{context, QStringLiteral("MorphSlider"), parent} {}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the signature of ui::SliderWidget::setRange, overridden.
void SliderImpl::setRange(std::int64_t minimum, std::int64_t maximum, std::int64_t step) {
    QObject* const control = part("control");
    if (control == nullptr) {
        return;
    }
    control->setProperty("from", static_cast<double>(minimum));
    control->setProperty("to", static_cast<double>(maximum));
    control->setProperty("stepSize", static_cast<double>(step));
}

void SliderImpl::setValue(std::int64_t value) {
    if (this->value() != value) {
        call("show", static_cast<double>(value));
    }
}

void SliderImpl::setValueText(std::string_view text) { item()->setProperty("valueText", toQString(text)); }

void SliderImpl::setOnChange(std::function<void(std::int64_t)> onChange) {
    relay().on(QStringLiteral("change"), [onChange = std::move(onChange)](QVariant const& payload) {
        if (onChange) {
            onChange(payload.toLongLong());
        }
    });
}

void SliderImpl::setOnCommit(std::function<void(std::int64_t)> onCommit) {
    relay().on(QStringLiteral("commit"), [onCommit = std::move(onCommit)](QVariant const& payload) {
        if (onCommit) {
            onCommit(payload.toLongLong());
        }
    });
}

std::int64_t SliderImpl::value() const {
    QObject const* const control = part("control");
    return control != nullptr ? static_cast<std::int64_t>(std::round(control->property("value").toDouble())) : 0;
}

std::string SliderImpl::shownText() const {
    QObject const* const label = part("valueLabel");
    return label != nullptr && label->property("visible").toBool() ? toUtf8(label->property("text").toString())
                                                                   : std::string{};
}

// ── FilePicker ────────────────────────────────────────────────────────────

std::string localPath(QString const& url) {
    QUrl const parsed{url};
    if (parsed.isLocalFile()) {
        return toUtf8(parsed.toLocalFile());
    }
    return toUtf8(url);
}

FilePickerImpl::FilePickerImpl(Context& context, ui::ContainerWidget* parent, ui::FilePickerMode mode)
    : FieldItemWidget{context, QStringLiteral("MorphFilePicker"), parent,
                      QVariantMap{{QStringLiteral("save"), mode == ui::FilePickerMode::Save}}} {
    // The browser's own chooser, when the embedder gave one: asked from the press, so the chooser opens inside the
    // user's click. The answer comes later, perhaps after this widget is gone, so it goes through the relay, which
    // calls nothing once the widget has been destroyed.
    relay().answer(QStringLiteral("browserPick"), [this, &context](QVariant const&) {
        auto const& pick = context.browserFilePicker();
        if (!pick) {
            return false;
        }
        QPointer<Relay> const relay = &this->relay();
        pick([relay](std::vector<std::string> const& tokens) {
            if (relay != nullptr && !tokens.empty()) {
                relay->fire(QStringLiteral("picked"), toQString(tokens.front()));
            }
        });
        return true;
    });
}

FilePickerImpl::~FilePickerImpl() {
    if (_release) {
        releaseUnless(_superseded, {});
        releaseUnless(_shown, {});
    }
}

void FilePickerImpl::releaseUnless(std::string& held, std::string const& kept) {
    if (!held.empty() && held != kept && _release) {
        _release(held);
    }
    held.clear();
}

void FilePickerImpl::setPath(std::string_view path) {
    std::string const value{path};
    _release = context().browserFileReleaser();
    // The application's value: a re-asserted older value refuses the pick it replaces, a new one ends both.
    releaseUnless(_superseded, value);
    releaseUnless(_shown, value);
    _shown = value;
    write("path", toQString(path));
}

void FilePickerImpl::setOnPicked(std::function<void(std::string)> onPicked) {
    relay().on(QStringLiteral("picked"), [this, onPicked = std::move(onPicked)](QVariant const& payload) {
        std::string path = localPath(payload.toString());
        // A dialog opened while the field could be edited may be answered once it cannot.
        if (!reachable() || read("readOnly").toBool()) {
            if (auto const release = context().browserFileReleaser(); release && path != _shown) {
                release(path);
            }
            return;
        }
        _release = context().browserFileReleaser();
        if (path != _shown) {
            // The pick is only asked for: the value it replaces stays held until the application keeps the pick
            // (a later value replaces both) or refuses it (`setPath` re-asserts the old value). An accepted pick is
            // not sent back, so the value before an unrefused pick goes at the next pick.
            releaseUnless(_superseded, path);
            _superseded = std::exchange(_shown, path);
        }
        write("path", toQString(path));
        if (onPicked) {
            onPicked(std::move(path));
        }
    });
}

std::string FilePickerImpl::shownText() const { return toUtf8(read("path").toString()); }

// ── ColorInput ────────────────────────────────────────────────────────────

ColorInputImpl::ColorInputImpl(Context& context, ui::ContainerWidget* parent)
    : FieldItemWidget{context, QStringLiteral("MorphColorInput"), parent} {
    relay().on(QStringLiteral("edit"), [this](QVariant const& payload) { typed(payload.toString()); });
    relay().on(QStringLiteral("pick"), [this](QVariant const& payload) { chosen(toUtf8(payload.toString())); });
}

void ColorInputImpl::setValue(std::string_view value) { call("show", toQString(value)); }

void ColorInputImpl::setSwatches(std::vector<ui::ColorSwatch> const& swatches) {
    QVariantList list;
    list.reserve(static_cast<qsizetype>(swatches.size()));
    for (ui::ColorSwatch const& swatch : swatches) {
        QVariantMap entry;
        entry.insert(QStringLiteral("color"), toQString(swatch.color));
        entry.insert(QStringLiteral("label"), toQString(swatch.label));
        list.append(entry);
    }
    write("swatches", list);
}

void ColorInputImpl::typed(QString const& text) {
    std::optional<std::string> const colour = ui::parseHexColor(toUtf8(text));
    if (!colour) {
        write("refusal", toQString(ui::notAColorMessage(toUtf8(text))));
        tellUnreadable(true);
        return;
    }
    chosen(*colour);
}

// The change handler may destroy the widget, so the commit handler is copied before either runs.
void ColorInputImpl::chosen(std::string const& colour) {
    call("show", toQString(colour));
    auto const change = _onChange;
    auto const commit = _onCommit;
    if (change) {
        change(colour);
    }
    if (commit) {
        commit(colour);
    }
}

std::string ColorInputImpl::shownText() const {
    QObject const* const hex = part("hexField");
    return hex != nullptr ? toUtf8(hex->property("text").toString()) : std::string{};
}

}  // namespace morph::qt_quick::detail
