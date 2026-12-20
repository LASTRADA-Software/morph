// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <QtQml/qqmlregistration.h>

#include <QColor>
#include <QObject>
#include <QQuickItem>
#include <QRgb>
#include <QStringList>

/// @file
/// @brief The MorphUi types QML checks an object against: a surface's colour scheme and the root of every widget.
///
/// They are C++ types because a type check against a type declared in a .qml file fails across engines. Qt gives such
/// a type one QMetaType per URL for the whole process, and resolves it to the compiled copy of the engine that loaded
/// the file last, while each engine compiles a copy of its own: an object of an older engine is then not of the type
/// its own QML names, so `as`, a typed property and a typed return give null there. A C++ type's meta-object is one
/// static object, the same in every engine.

namespace morph::qt_quick::detail {

/// Keeps the module's type registration in a static link: an engine registers these types when it imports MorphUi,
/// through a function the linker drops unless something names it. Every path that gives an engine MorphUi calls this.
void keepModuleTypes() noexcept;

/// The colour roles of one surface, with the ui-theme/1 defaults (`MorphScheme`). Theme binds the roles a surface
/// does not set to its own, and applyTheme sets every role of a theme's own surface from the theme resolved with that
/// surface's layer.
class Scheme : public QObject {
    Q_OBJECT
    QML_NAMED_ELEMENT(MorphScheme)
    Q_PROPERTY(QColor surface MEMBER _surface NOTIFY surfaceChanged FINAL)
    Q_PROPERTY(QColor text MEMBER _text NOTIFY textChanged FINAL)
    Q_PROPERTY(QColor muted MEMBER _muted NOTIFY mutedChanged FINAL)
    Q_PROPERTY(QColor accent MEMBER _accent NOTIFY accentChanged FINAL)
    Q_PROPERTY(QColor focus MEMBER _focus NOTIFY focusChanged FINAL)
    Q_PROPERTY(QColor selection MEMBER _selection NOTIFY selectionChanged FINAL)
    // The text of a selected list item: `color.selectionText`, when the surface has one (`hasSelectionText`), and the
    // surface's text colour when not.
    Q_PROPERTY(QColor selectionText MEMBER _selectionText NOTIFY selectionTextChanged FINAL)
    Q_PROPERTY(bool hasSelectionText MEMBER _hasSelectionText NOTIFY hasSelectionTextChanged FINAL)
    Q_PROPERTY(QColor selectedText READ selectedText NOTIFY selectedTextChanged FINAL)
    // The colour of an input's placeholder: `color.placeholder`, when the surface has one (`hasPlaceholder`), and the
    // surface's muted colour when not.
    Q_PROPERTY(QColor placeholder MEMBER _placeholder NOTIFY placeholderChanged FINAL)
    Q_PROPERTY(bool hasPlaceholder MEMBER _hasPlaceholder NOTIFY hasPlaceholderChanged FINAL)
    Q_PROPERTY(QColor placeholderText READ placeholderText NOTIFY placeholderTextChanged FINAL)
    Q_PROPERTY(QColor border MEMBER _border NOTIFY borderChanged FINAL)
    // The neutral tone's text, fill, outline and marker: `color.neutral` and its `.bg`, `.border` and `.dot`.
    Q_PROPERTY(QColor neutral MEMBER _neutral NOTIFY neutralChanged FINAL)
    Q_PROPERTY(QColor neutralBg MEMBER _neutralBg NOTIFY neutralBgChanged FINAL)
    Q_PROPERTY(QColor neutralBorder MEMBER _neutralBorder NOTIFY neutralBorderChanged FINAL)
    Q_PROPERTY(QColor neutralDot MEMBER _neutralDot NOTIFY neutralDotChanged FINAL)
    // The fill under a hovered or pressed list item, ghost button, segmented option and menu entry; and the unfilled
    // part of a progress bar and the segmented select's track.
    Q_PROPERTY(QColor hover MEMBER _hover NOTIFY hoverChanged FINAL)
    Q_PROPERTY(QColor track MEMBER _track NOTIFY trackChanged FINAL)
    // A text input's, a text area's, a select's, a date input's, a check box's and a normal button's fill and outline;
    // the rule between the rows of a table or a divided list.
    Q_PROPERTY(QColor controlSurface MEMBER _controlSurface NOTIFY controlSurfaceChanged FINAL)
    Q_PROPERTY(QColor controlBorder MEMBER _controlBorder NOTIFY controlBorderChanged FINAL)
    Q_PROPERTY(QColor divider MEMBER _divider NOTIFY dividerChanged FINAL)
    // Whether the outlines of the controls on this surface are stroked in dashes: `border.style`.
    Q_PROPERTY(bool borderDashed MEMBER _borderDashed NOTIFY borderDashedChanged FINAL)
    // Whether a selected list item is drawn as a plain fill, with its label in the text colour and no accent bar:
    // `list.selection`.
    Q_PROPERTY(bool listSelectionFill MEMBER _listSelectionFill NOTIFY listSelectionFillChanged FINAL)
    Q_PROPERTY(QColor error MEMBER _error NOTIFY errorChanged FINAL)
    Q_PROPERTY(QColor success MEMBER _success NOTIFY successChanged FINAL)
    Q_PROPERTY(QColor info MEMBER _info NOTIFY infoChanged FINAL)
    Q_PROPERTY(QColor warn MEMBER _warn NOTIFY warnChanged FINAL)
    // A tone's fill, outline and marker: `color.<ok|warn|err|info>.<bg|border|dot>`.
    Q_PROPERTY(QColor successBg MEMBER _successBg NOTIFY successBgChanged FINAL)
    Q_PROPERTY(QColor successBorder MEMBER _successBorder NOTIFY successBorderChanged FINAL)
    Q_PROPERTY(QColor successDot MEMBER _successDot NOTIFY successDotChanged FINAL)
    Q_PROPERTY(QColor warnBg MEMBER _warnBg NOTIFY warnBgChanged FINAL)
    Q_PROPERTY(QColor warnBorder MEMBER _warnBorder NOTIFY warnBorderChanged FINAL)
    Q_PROPERTY(QColor warnDot MEMBER _warnDot NOTIFY warnDotChanged FINAL)
    Q_PROPERTY(QColor errorBg MEMBER _errorBg NOTIFY errorBgChanged FINAL)
    Q_PROPERTY(QColor errorBorder MEMBER _errorBorder NOTIFY errorBorderChanged FINAL)
    Q_PROPERTY(QColor errorDot MEMBER _errorDot NOTIFY errorDotChanged FINAL)
    Q_PROPERTY(QColor infoBg MEMBER _infoBg NOTIFY infoBgChanged FINAL)
    Q_PROPERTY(QColor infoBorder MEMBER _infoBorder NOTIFY infoBorderChanged FINAL)
    Q_PROPERTY(QColor infoDot MEMBER _infoDot NOTIFY infoDotChanged FINAL)
    // A table's header background; transparent draws no fill, matching a table with no theme-set header.
    Q_PROPERTY(QColor tableHeader MEMBER _tableHeader NOTIFY tableHeaderChanged FINAL)
    // The rule under a table's header; transparent draws none.
    Q_PROPERTY(QColor tableHeaderRule MEMBER _tableHeaderRule NOTIFY tableHeaderRuleChanged FINAL)
    // A chart's series colours, in drawing order: `color.chart.1` to `color.chart.4`.
    Q_PROPERTY(QColor chart1 MEMBER _chart1 NOTIFY chart1Changed FINAL)
    Q_PROPERTY(QColor chart2 MEMBER _chart2 NOTIFY chart2Changed FINAL)
    Q_PROPERTY(QColor chart3 MEMBER _chart3 NOTIFY chart3Changed FINAL)
    Q_PROPERTY(QColor chart4 MEMBER _chart4 NOTIFY chart4Changed FINAL)

public:
    /// A scheme with the default roles.
    /// @param parent The owner.
    explicit Scheme(QObject* parent = nullptr);

    /// `hasSelectionText ? selectionText : text`.
    [[nodiscard]] QColor selectedText() const { return _hasSelectionText ? _selectionText : _text; }
    /// `hasPlaceholder ? placeholder : muted`.
    [[nodiscard]] QColor placeholderText() const { return _hasPlaceholder ? _placeholder : _muted; }

signals:
    void surfaceChanged();
    void textChanged();
    void mutedChanged();
    void accentChanged();
    void focusChanged();
    void selectionChanged();
    void selectionTextChanged();
    void hasSelectionTextChanged();
    void selectedTextChanged();
    void placeholderChanged();
    void hasPlaceholderChanged();
    void placeholderTextChanged();
    void borderChanged();
    void neutralChanged();
    void neutralBgChanged();
    void neutralBorderChanged();
    void neutralDotChanged();
    void hoverChanged();
    void trackChanged();
    void controlSurfaceChanged();
    void controlBorderChanged();
    void dividerChanged();
    void borderDashedChanged();
    void listSelectionFillChanged();
    void errorChanged();
    void successChanged();
    void infoChanged();
    void warnChanged();
    void successBgChanged();
    void successBorderChanged();
    void successDotChanged();
    void warnBgChanged();
    void warnBorderChanged();
    void warnDotChanged();
    void errorBgChanged();
    void errorBorderChanged();
    void errorDotChanged();
    void infoBgChanged();
    void infoBorderChanged();
    void infoDotChanged();
    void tableHeaderChanged();
    void tableHeaderRuleChanged();
    void chart1Changed();
    void chart2Changed();
    void chart3Changed();
    void chart4Changed();

private:
    QColor _surface{QRgb{0xffffff}};
    QColor _text{QRgb{0x1d1d1f}};
    QColor _muted{QRgb{0x636366}};
    QColor _accent{QRgb{0x1565c0}};
    QColor _focus{QRgb{0x1565c0}};
    QColor _selection{QRgb{0xcfe3ff}};
    QColor _selectionText{QRgb{0x1d1d1f}};
    bool _hasSelectionText = false;
    QColor _placeholder{QRgb{0x636366}};
    bool _hasPlaceholder = false;
    QColor _border{QRgb{0xc7c7cc}};
    QColor _neutral{QRgb{0x636366}};
    QColor _neutralBg{QColor::fromRgba(0x26636366)};
    QColor _neutralBorder{QRgb{0x636366}};
    QColor _neutralDot{QRgb{0x636366}};
    QColor _hover{QColor::fromRgba(0x141d1d1f)};
    QColor _track{QRgb{0xe5e5ea}};
    QColor _controlSurface{QRgb{0xffffff}};
    QColor _controlBorder{QRgb{0x8e8e93}};
    QColor _divider{QRgb{0xdcdce0}};
    bool _borderDashed = false;
    bool _listSelectionFill = false;
    QColor _error{QRgb{0xc62828}};
    QColor _success{QRgb{0x2e7d32}};
    QColor _info{QRgb{0x1565c0}};
    QColor _warn{QRgb{0x995a00}};
    QColor _successBg{QRgb{0xe8f5e9}};
    QColor _successBorder{QRgb{0xa5d6a7}};
    QColor _successDot{QRgb{0x2e7d32}};
    QColor _warnBg{QRgb{0xfff4e5}};
    QColor _warnBorder{QRgb{0xffcc80}};
    QColor _warnDot{QRgb{0x995a00}};
    QColor _errorBg{QRgb{0xfdecea}};
    QColor _errorBorder{QRgb{0xef9a9a}};
    QColor _errorDot{QRgb{0xc62828}};
    QColor _infoBg{QRgb{0xe3f2fd}};
    QColor _infoBorder{QRgb{0x90caf9}};
    QColor _infoDot{QRgb{0x1565c0}};
    QColor _tableHeader{QColor::fromRgba(0x00000000)};
    QColor _tableHeaderRule{QColor::fromRgba(0x00000000)};
    QColor _chart1{QRgb{0x0072b2}};
    QColor _chart2{QRgb{0xc25400}};
    QColor _chart3{QRgb{0x00805e}};
    QColor _chart4{QRgb{0xa8508a}};
};

/// The root of every MorphUi component (`MorphItem`, which `MorphWidget` is): the properties a container reads from
/// the widgets in it, which it reaches through a check of their type. MorphWidget declares the rest and binds
/// `baseMinimumWidth`; C++ writes the others.
class WidgetItem : public QQuickItem {
    Q_OBJECT
    QML_NAMED_ELEMENT(MorphItem)
    // Sizing per dimension: 0 content, 1 fixed (amount units), 2 stretch (amount is the weight), 3 percent (amount is
    // the share of the width inside the padding of the row or splitter the widget is in; a width only).
    Q_PROPERTY(int widthKind MEMBER _widthKind NOTIFY widthKindChanged FINAL)
    Q_PROPERTY(int widthAmount MEMBER _widthAmount NOTIFY widthAmountChanged FINAL)
    Q_PROPERTY(int heightKind MEMBER _heightKind NOTIFY heightKindChanged FINAL)
    Q_PROPERTY(int heightAmount MEMBER _heightAmount NOTIFY heightAmountChanged FINAL)
    // Where the widget sits across its container's axis, overriding the container's `crossAlign`: -1 none, 0 stretch,
    // 1 start, 2 center, 3 end.
    Q_PROPERTY(int alignSelf MEMBER _alignSelf NOTIFY alignSelfChanged FINAL)
    // The bounds the extent is clamped into, in units; -1 for none.
    Q_PROPERTY(int minWidthUnits MEMBER _minWidthUnits NOTIFY minWidthUnitsChanged FINAL)
    Q_PROPERTY(int maxWidthUnits MEMBER _maxWidthUnits NOTIFY maxWidthUnitsChanged FINAL)
    Q_PROPERTY(int minHeightUnits MEMBER _minHeightUnits NOTIFY minHeightUnitsChanged FINAL)
    Q_PROPERTY(int maxHeightUnits MEMBER _maxHeightUnits NOTIFY maxHeightUnitsChanged FINAL)
    // The grid columns the widget spans.
    Q_PROPERTY(int columnSpan MEMBER _columnSpan NOTIFY columnSpanChanged FINAL)
    // False for a kind whose width is its label (a button, a badge, a checkbox): it keeps that width at the start of
    // the line it fills, as the terminal draws it.
    Q_PROPERTY(bool fillsAcross MEMBER _fillsAcross NOTIFY fillsAcrossChanged FINAL)
    // Whether this widget hands the width it has to each widget in it, as a row of actions in a sheet's footer does:
    // the widget's content item holds them, so each takes a share of the row's spare width, whatever its own sizing.
    Q_PROPERTY(bool sharesWidth MEMBER _sharesWidth NOTIFY sharesWidthChanged FINAL)
    // The narrowest the widget can be laid out without losing content, in pixels: a text that wraps can be as narrow
    // as its widest word. -1 for a widget that cannot be narrower than its natural width (a button, a fixed-width
    // input). A wrapping row counts each child by the lesser of its basis and this.
    Q_PROPERTY(qreal shrinkWidth MEMBER _shrinkWidth NOTIFY shrinkWidthChanged FINAL)
    // The width the widget asks for however wide it is laid out, in pixels; -1 when it has none apart from its
    // `implicitWidth`. A widget whose `implicitWidth` follows the width it is given (a table, a text that wraps rich
    // text) states here what it would ask for if it did not, so a table that sizes its columns by their cells'
    // widths does not feed its own result back to itself.
    Q_PROPERTY(qreal widthFreeNatural MEMBER _widthFreeNatural NOTIFY widthFreeNaturalChanged FINAL)
    // The least width without a share, which MorphWidget binds: the document's `minWidth`, else the content's minimum
    // where it is honoured; -1 for none.
    Q_PROPERTY(qreal baseMinimumWidth MEMBER _baseMinimumWidth NOTIFY baseMinimumWidthChanged FINAL)
    // The key chords the widget declares, which it runs itself.
    Q_PROPERTY(QStringList chords MEMBER _chords NOTIFY chordsChanged FINAL)

public:
    /// An item with the defaults: content-sized, unbounded, filling across.
    /// @param parent The parent item.
    explicit WidgetItem(QQuickItem* parent = nullptr) : QQuickItem{parent} {}

signals:
    void widthKindChanged();
    void widthAmountChanged();
    void heightKindChanged();
    void heightAmountChanged();
    void alignSelfChanged();
    void minWidthUnitsChanged();
    void maxWidthUnitsChanged();
    void minHeightUnitsChanged();
    void maxHeightUnitsChanged();
    void columnSpanChanged();
    void fillsAcrossChanged();
    void sharesWidthChanged();
    void shrinkWidthChanged();
    void widthFreeNaturalChanged();
    void baseMinimumWidthChanged();
    void chordsChanged();

private:
    int _widthKind = 0;
    int _widthAmount = 0;
    int _heightKind = 0;
    int _heightAmount = 0;
    int _alignSelf = -1;
    int _minWidthUnits = -1;
    int _maxWidthUnits = -1;
    int _minHeightUnits = -1;
    int _maxHeightUnits = -1;
    int _columnSpan = 1;
    bool _fillsAcross = true;
    bool _sharesWidth = false;
    qreal _shrinkWidth = -1;
    qreal _widthFreeNatural = -1;
    qreal _baseMinimumWidth = -1;
    QStringList _chords;
};

}  // namespace morph::qt_quick::detail
