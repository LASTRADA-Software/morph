# `morph::json::write` — design

`morph::json::write(value)` (`include/morph/util/json_write.hpp`) writes any value glaze can write as JSON text, with
every ASCII control byte inside a string escaped as `\uXXXX`. It returns `std::expected<std::string,
glz::error_ctx>`: the text, or glaze's error when the value cannot be written.

## Why one writer

glaze's default write options leave U+0000 through U+001F raw inside a string. That is not JSON (RFC 8259 requires
them escaped), and glaze's own reader refuses it, so a value holding such a byte writes text that does not read
back. Once the same string also holds a character glaze escapes (a quote, a backslash), glaze's chunked fast path
rewrites the control byte as two NULs while writing, so the damage cannot be repaired after the fact: the escaping has
to happen inside the writer. A vertical tab, what a line break pasted from a word processor carries, is enough.

A writer that leaves the option off looks no different from one that sets it, and a test of one writer says nothing
about the next, so the option is set in one place, `morph::json::write`, and a check keeps writes on it (below).

## Rules

- **Escaped, always.** Text `write` returns never holds a raw byte from U+0000 to U+001F; each is `\uXXXX`.
- **Lossless.** `glz::read_json` of `write(value)` gives back a value equal to `value`, for every string, including
  ones holding each control byte alone, after a quote or after a backslash. Reading needs no counterpart: glaze's
  reader already accepts the escapes.
- **Otherwise glaze's output.** A value with no control byte in it writes the same text as `glz::write_json`: numbers,
  keys and structure are untouched.
- **One way in.** A glaze write in `include/morph` or `src` goes through `morph::json::write` or through options
  that set `escape_control_characters` (an `EscapingWriteOpts`). `scripts/check_json_writers.py`, run in CI with its
  self-test, counts the direct writes that do neither, per file, against `scripts/json_writer_allowlist.json`: a new
  file with one, or a listed file with more than its count, fails; a listed file with fewer fails too, until its count
  is lowered, so the list only shrinks. A file stays on the list while its writes have not been moved; a write that
  can never carry text (a number, an enum) may stay, and the list is where that is visible.

## Failure

`write` fails only where glaze's writer does; it never throws. A caller decides what a failure means: the table's
writers write nothing (an empty state, which reads as no state), and a selection's filter writes `null`, which a
selection reader refuses, never `{}`, which would read as no filter (see [table.md](../table/table.md#a-selection-of-the-view)).

## Platform

Nothing differs between platforms: the escapes are ASCII, and the text is UTF-8 bytes as given.

## Out of scope

Escaping U+007F and the C1 controls (U+0080–U+009F): JSON does not require it and glaze's reader accepts them raw.
