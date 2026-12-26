// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <QHash>
#include <QJSValue>
#include <QMetaMethod>
#include <QMetaProperty>
#include <QMetaType>
#include <QObject>
#include <QPointer>
#include <QVariant>
#include <algorithm>
#include <array>
#include <string_view>

namespace morph::qt_quick::detail {

/// Keeps one engine's `Theme` equal to another's: every property a theme or the context writes is copied when made
/// and whenever it changes. `Theme` is a singleton of each engine, so a component made in the contained engine draws
/// by the backend's theme only through this.
class ThemeMirror final : public QObject {
    Q_OBJECT

public:
    /// Copies @p from to @p onto from now on, until either is destroyed. @p onto owns the mirror.
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): read from the first, written to the second, as the names say
    ThemeMirror(QObject& from, QObject& onto) : QObject{&onto}, _from{&from}, _onto{&onto} {
        QMetaObject const* const meta = from.metaObject();
        QMetaMethod const slot = metaObject()->method(metaObject()->indexOfSlot("copyChanged()"));
        for (int index = 0; index < meta->propertyCount(); ++index) {
            QMetaProperty const property = meta->property(index);
            if (!property.isWritable() || !carried(property.name())) {
                continue;
            }
            copy(index);
            if (property.hasNotifySignal()) {
                _bySignal.insert(property.notifySignalIndex(), index);
                QObject::connect(&from, property.notifySignal(), this, slot);
            }
        }
    }

    /// The theme it copies.
    [[nodiscard]] QObject const* source() const noexcept { return _from; }

private Q_SLOTS:
    void copyChanged() {
        if (auto const found = _bySignal.constFind(senderSignalIndex()); found != _bySignal.constEnd()) {
            copy(*found);
        }
    }

private:  // NOLINT(readability-redundant-access-specifiers): ends the slots
    /// Whether @p name is a value, not a record of objects that belong to the engine they were made in.
    [[nodiscard]] static bool carried(std::string_view name) {
        constexpr std::array<std::string_view, 4> kOwn{"objectName", "extraOwnSchemes", "extraSchemes",
                                                       "styledSurfaces"};
        return !std::ranges::contains(kOwn, name);
    }

    void copy(int index) {
        if (_from == nullptr || _onto == nullptr) {
            return;
        }
        QMetaProperty const property = _from->metaObject()->property(index);
        QVariant value = property.read(_from);
        // A script value belongs to its engine; its content does not.
        if (value.metaType() == QMetaType::fromType<QJSValue>()) {
            value = value.value<QJSValue>().toVariant();
        }
        _onto->setProperty(property.name(), value);
    }

    QPointer<QObject> _from;
    QPointer<QObject> _onto;
    QHash<int, int> _bySignal;
};

}  // namespace morph::qt_quick::detail
