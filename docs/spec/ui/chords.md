# Chords — design

Design spec for `include/morph/ui/detail/chord.hpp`: the one grammar a keyboard chord such as `"Ctrl+S"` is written
in, the set of chords every backend recognises, and the subset a `ui/1` document may declare.

Read this before adding a key name, a modifier or a backend, and before changing what a document's `keys` accepts.
Who receives a chord that is pressed is the backend contract's [Chords](backend_contract.md) rule; this file says
only which strings are chords and which key each names.

## Contents

- [Two sets](#two-sets)
- [The grammar](#the-grammar)
- [The document subset](#the-document-subset)
- [One parser, one owner](#one-parser-one-owner)
- [Mapping to a backend's keys](#mapping-to-a-backends-keys)
- [Platform](#platform)
- [Limits and closed sets](#limits-and-closed-sets)
- [Tests](#tests)

## Two sets

There are two sets of chords, one inside the other:

1. **The backend set**: every chord `parseChord` reads. A chord the framework or a host declares through
   `Widget::setKeys`, `KeyBinding::chord` or a menu entry's `keys` is one of these, and every backend recognises
   every one of them as the same key and modifiers.
2. **The document subset**: the chords a `ui/1` document may declare in `keys`, which `checkDocumentChord` decides at
   load. It is narrower in its keys and excludes the chords the workspace shell reserves.

A chord in the document subset is always in the backend set; the reverse does not hold.

## The grammar

A chord is zero or more modifiers, each followed by `+`, and then exactly one key name.

- **Modifiers** are `Ctrl`, `Shift`, `Alt` and `Meta`. They may come in any order; a chord that names one twice is
  refused (`ChordError::Modifier`).
- **Key names** are:
  - one printable ASCII character from `!` (0x21) to `~` (0x7E). A letter is the same key in either case: `Ctrl+s`
    and `Ctrl+S` are one chord, and a capital letter never implies Shift — Shift is written (`Shift+S`).
  - `F1` to `F24`, written without a leading zero.
  - `Enter`, `Esc`, `Escape`, `Tab`, `Space`, `Backspace`, `Delete`, `Insert`, `Home`, `End`, `PageUp`, `PageDown`,
    `Up`, `Down`, `Left`, `Right`.
- **A plus key.** The key name is what follows the last `+` that is not itself the key: `Ctrl++` is Ctrl and the `+`
  key, and `+` alone is the `+` key. `Ctrl+` names no key and is refused (`ChordError::KeyName`).

Normative rules:

- Every name must be spelled exactly as listed, case included. `ctrl+s`, `CTRL+S`, `enter` and `Pagedown` are
  refused, never read as the nearest name.
- The only alias is `Escape` for `Esc`. No other alias is recognised: `Control`, `Super`, `Cmd`, `Return`, `Del` and
  `Ins` are refused.
- Space is the `Space` key name, never the character ` `; DEL (0x7F), control characters and any byte above 0x7F
  are refused as keys.
- A chord that does not parse matches no key press on any backend, and `chordKey` gives none for it.

Why exact case and so few aliases: the chords a document writes, the chords the framework declares and the chord a
test presses through `RecordingBackend::press` are compared as strings in several places (the recording backend finds
a declared chord by string equality, and handlers compare the chord they receive with the one they declared). One
spelling per name keeps those comparisons meaningful, and keeps a chord that works on one backend from being an
unrecognised string on another. `Escape` stays because the framework's own widgets (the grid, the shell frame's
search) declare it and match it by that string.

## The document subset

`checkDocumentChord` accepts a chord in a document's `keys` (top level, or on a node) when all of these hold:

- it parses under [the grammar](#the-grammar); a bad or repeated modifier is refused with "is not a chord", any other
  failure with "does not end in a key name";
- its key is a letter or a digit, `F1` to `F24`, or one of `Enter`, `Esc`, `Tab`, `Space`, `Delete`, `Up`, `Down`,
  `Left`, `Right`. Punctuation, `Escape` (a document spells it `Esc`), `Backspace`, `Insert`, `Home`, `End`,
  `PageUp` and `PageDown` are refused with "does not end in a key name";
- it is not one of the workspace shell's chords: `Ctrl+Tab`, `Ctrl+Shift+Tab`, `Ctrl+W` and `Ctrl+K`, with exactly
  those modifiers in any order and the letter in either case. These are refused with "is reserved for the workspace
  shell". The same key with another set of modifiers (`Ctrl+Alt+Tab`, `Ctrl+Shift+W`, `Alt+K`) is not reserved.

Why the subset is narrower: `ui/1` is a wire vocabulary that every client reading it must accept, so it grows only by
a versioned change; the backend set is the framework's own and may name keys a document has no use for.

## One parser, one owner

`parseChord` is the only code that reads a chord's text. The document check (`checkDocumentChord`, called by the
loader), the Qt Quick backend (`src/qt_quick/keys.cpp`) and the terminal backend (`src/tui/chord.cpp`) all call it and
work on the `Chord` it returns. A backend never splits a chord's text itself.

## Mapping to a backend's keys

Each backend maps a `Chord` to its own key code with a `switch` over `ChordKey` that has no `default`, so a key added
to the enum fails to compile until every backend maps it.

| `ChordKey` | Qt Quick | Terminal |
|---|---|---|
| `Character` | the character's code point; a letter is `Qt::Key_A`…`Qt::Key_Z` | the character's code point, a letter lowered |
| `Function` | `Qt::Key_F1` + n − 1 | `KeyCode::F1`…`KeyCode::F24` |
| `Enter` | `Qt::Key_Return`, and also matches `Qt::Key_Enter` | `KeyCode::Enter` |
| `Escape` | `Qt::Key_Escape` | `KeyCode::Escape` |
| `Tab` | `Qt::Key_Tab`; with Shift, also matches `Qt::Key_Backtab` | `KeyCode::Tab` |
| `Space` | `Qt::Key_Space` | the code point of space |
| `Backspace`, `Delete`, `Insert`, `Home`, `End`, `PageUp`, `PageDown`, arrows | the `Qt::Key_` of the same name | the `KeyCode` of the same name |

| Modifier | Qt Quick | Terminal |
|---|---|---|
| `Ctrl` | `Qt::ControlModifier` | `Modifier::Ctrl` |
| `Shift` | `Qt::ShiftModifier` | `Modifier::Shift` |
| `Alt` | `Qt::AltModifier` | `Modifier::Alt` |
| `Meta` | `Qt::MetaModifier` | `Modifier::Super` |

Matching rules every backend follows:

- A key press matches a chord only when the modifiers pressed are exactly the chord's. Modifiers that are not chord
  modifiers (the keypad flag on Qt, Caps Lock and Num Lock on the terminal) are ignored.
- On the terminal the keypad's keys are the main keys: its Enter is `Enter`, its digits, signs and arrows theirs.
- On the terminal a chord of Shift and a symbol or a digit is matched by the symbol typed and, for a terminal that
  reports the key without Shift, by the key a US keyboard types it with: `Ctrl+Shift+=` matches `+` and `=` with Shift.
- `chordKey(chord)` gives the press the platform sends for the chord, and that press always matches the chord.

## Platform

- **macOS on Qt Quick.** Qt reports the Command key as `Qt::ControlModifier` and the Control key as
  `Qt::MetaModifier`, so `Ctrl+S` is Command-S there and `Meta+S` is Control-S. The grammar does not change by
  platform; the mapping is Qt's.
- **Shift on punctuation (Qt Quick).** A chord naming Shift and `=` also matches `+`, which Shift+= reports on a
  layout that puts `+` on that key. No other layout translation is made.
- **Terminals without a keyboard protocol.** A legacy terminal reports Shift+S as `S` with no Shift, so the terminal
  backend reads a capital letter pressed without a reported Shift as Shift and the letter. Such a terminal cannot
  report `Meta` (Super) or many modified named keys at all; a chord naming them is recognised and never fires there.
- The grammar reads bytes, not locale-dependent characters: no case folding beyond ASCII letters is done, so the
  result is the same on every platform CI runs.

## Limits and closed sets

- The modifiers are a closed set of four; any other name in a modifier position is refused.
- The key names are a closed set; an unknown name is refused, never treated as the nearest known one.
- Function keys run from `F1` to `F24` inclusive; `F0`, `F25` and `F01` are refused.
- A chord has at most four modifiers, because each may appear once.
- States, lifetime and key scope do not apply: parsing is a pure function of the text, and a chord is unique within
  the `keys` of the one node that declares it (the backend contract says which node receives it).

## Tests

- `tests/ui/chord_cases.hpp` holds the shared cases: the union of names and forms any reader has accepted, each with
  whether a backend recognises it and what a document does with it.
- `morph_ui_document_tests` runs every case through `parseChord` and through the document loader; the terminal and
  Qt Quick suites run every case through their `chordKey` and `chordMatches`/`matchesChord`, so all three agree on
  every case.
- Each backend suite checks every `ChordKey` and modifier against its own key code, from a table written in the test.
