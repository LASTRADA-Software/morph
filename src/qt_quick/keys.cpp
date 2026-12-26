// SPDX-License-Identifier: Apache-2.0

#include "qt_quick/keys.hpp"

#include <QByteArray>
#include <QKeyCombination>
#include <QKeySequence>
#include <charconv>
#include <cstdint>
#include <expected>
#include <memory>
#include <morph/ui/detail/chord.hpp>
#include <string>
#include <system_error>
#include <utility>
#include <variant>

namespace morph::qt_quick::detail {

QString toQString(std::string_view text) {
    return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
}

std::string toUtf8(QString const& text) {
    QByteArray const bytes = text.toUtf8();
    return std::string{bytes.constData(), static_cast<std::size_t>(bytes.size())};
}

QString encodeKey(ui::Key const& key) {
    if (auto const* const number = std::get_if<std::int64_t>(&key)) {
        return QStringLiteral("i:") + QString::number(*number);
    }
    return QStringLiteral("s:") + toQString(std::get<std::string>(key));
}

std::optional<ui::Key> decodeKey(QString const& text) {
    if (text.startsWith(QStringLiteral("s:"))) {
        return ui::Key{toUtf8(text.mid(2))};
    }
    if (!text.startsWith(QStringLiteral("i:"))) {
        return std::nullopt;
    }
    std::string const digits = toUtf8(text.mid(2));
    std::int64_t number = 0;
    char const* const last = std::to_address(digits.cend());
    auto const [end, error] = std::from_chars(digits.data(), last, number);
    if (error != std::errc{} || end != last || digits.empty()) {
        return std::nullopt;
    }
    return ui::Key{number};
}

namespace {

using ui::detail::ChordKey;
using ui::detail::ChordModifier;

Qt::Key qtKeyOf(ui::detail::Chord const& chord) {
    switch (chord.key) {
        case ChordKey::Character:
            // Qt's code for a printable ASCII key is the character's code point, a letter's its capital's.
            return static_cast<Qt::Key>(chord.character);
        case ChordKey::Function:
            return static_cast<Qt::Key>(Qt::Key_F1 + (chord.function - 1));
        case ChordKey::Enter:
            return Qt::Key_Return;
        case ChordKey::Escape:
            return Qt::Key_Escape;
        case ChordKey::Tab:
            return Qt::Key_Tab;
        case ChordKey::Space:
            return Qt::Key_Space;
        case ChordKey::Backspace:
            return Qt::Key_Backspace;
        case ChordKey::Delete:
            return Qt::Key_Delete;
        case ChordKey::Insert:
            return Qt::Key_Insert;
        case ChordKey::Home:
            return Qt::Key_Home;
        case ChordKey::End:
            return Qt::Key_End;
        case ChordKey::PageUp:
            return Qt::Key_PageUp;
        case ChordKey::PageDown:
            return Qt::Key_PageDown;
        case ChordKey::Up:
            return Qt::Key_Up;
        case ChordKey::Down:
            return Qt::Key_Down;
        case ChordKey::Left:
            return Qt::Key_Left;
        case ChordKey::Right:
            return Qt::Key_Right;
        default:
            // `default:` only for -Wswitch-default; every enumerator is listed, so -Wswitch-enum still names this
            // switch when one is added.
            return Qt::Key_unknown;
    }
}

// The chord as written: the key it names and its modifiers, before what the platform sends for it.
std::optional<QKeyCombination> parseChord(std::string_view text) {
    std::expected<ui::detail::Chord, ui::detail::ChordError> const chord = ui::detail::parseChord(text);
    if (!chord) {
        return std::nullopt;
    }
    Qt::KeyboardModifiers modifiers;
    modifiers.setFlag(Qt::ControlModifier, chord->has(ChordModifier::Ctrl));
    modifiers.setFlag(Qt::ShiftModifier, chord->has(ChordModifier::Shift));
    modifiers.setFlag(Qt::AltModifier, chord->has(ChordModifier::Alt));
    modifiers.setFlag(Qt::MetaModifier, chord->has(ChordModifier::Meta));
    return QKeyCombination{modifiers, qtKeyOf(*chord)};
}

}  // namespace

std::optional<QKeyCombination> chordKey(std::string_view chord) {
    std::optional<QKeyCombination> const parsed = parseChord(chord);
    if (parsed && parsed->key() == Qt::Key_Tab && parsed->keyboardModifiers().testFlag(Qt::ShiftModifier)) {
        return QKeyCombination{parsed->keyboardModifiers(), Qt::Key_Backtab};
    }
    return parsed;
}

QString chordText(std::string_view chord) {
    std::optional<QKeyCombination> const parsed = parseChord(chord);
    return parsed ? QKeySequence{*parsed}.toString(QKeySequence::NativeText) : toQString(chord);
}

bool chordMatches(std::string_view chord, int key, Qt::KeyboardModifiers modifiers) {
    std::optional<QKeyCombination> const wanted = parseChord(chord);
    if (!wanted) {
        return false;
    }
    Qt::KeyboardModifiers pressed = modifiers & ~Qt::KeyboardModifiers{Qt::KeypadModifier};
    // Qt delivers Shift+Tab as Backtab, with Shift held.
    if (key == Qt::Key_Backtab) {
        key = Qt::Key_Tab;
        pressed |= Qt::ShiftModifier;
    }
    if (pressed != wanted->keyboardModifiers()) {
        return false;
    }
    if (wanted->key() == Qt::Key_Return) {
        return key == Qt::Key_Return || key == Qt::Key_Enter;
    }
    // Shift+= arrives as `+` on layouts that put `+` on the `=` key, so a chord naming Shift and `=` takes either.
    if (wanted->key() == Qt::Key_Equal && pressed.testFlag(Qt::ShiftModifier)) {
        return key == Qt::Key_Equal || key == Qt::Key_Plus;
    }
    return key == wanted->key();
}

}  // namespace morph::qt_quick::detail
