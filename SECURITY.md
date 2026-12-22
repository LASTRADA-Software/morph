# Security Policy

## Reporting a vulnerability

Please report suspected vulnerabilities **privately** via GitHub's security
advisories for this repository:
<https://github.com/LASTRADA-Software/morph/security/advisories/new>
("Report a vulnerability" on the Security tab). Do **not** open a public
issue for a suspected vulnerability.

A useful report names the affected header or spec
(e.g. `include/morph/session/session_auth.hpp`, `docs/spec/core/wire.md`), includes a
minimal reproduction (a wire envelope or token payload where relevant), and
sketches the impact. We aim to acknowledge reports within a few business days
and ask for coordinated disclosure until a fix ships.

## Supported versions

morph is pre-1.0 (`0.x`, per [Semantic Versioning](https://semver.org/)): only
the latest `master` is supported, and fixes are not backported. The
supported-version and deprecation policy morph commits to **starting at
1.0** is published — see `docs/spec/VERSIONING.md`.

## Scope

morph's security model is specified in `docs/spec/security.md` — the trust
model, authenticated sessions, and an explicit list of what morph does **not**
provide. In scope for a report is any **deviation from the documented
guarantees**, for example:

- token forgery, signature-verification bypass, or expiry/skew handling flaws
  in `session_auth.hpp`;
- authorization bypass around `IAuthorizer::authorize` / `authenticate` /
  `authorizeInstance` (e.g. an unverified principal reaching a model as
  authoritative);
- wire-hardening failures beyond the documented caveats — e.g. the
  `kMaxEnvelopeBytes` cap not being enforced, or memory-safety issues in
  envelope/action decoding;
- log sanitisation failures that let untrusted input forge log lines.

**Out of scope** are the *documented* limitations, listed in
`docs/spec/security.md` under "Residual limitations & hardening checklist".
Among them:

- the default authorizer, and the default of every authorization hook, allows
  everything;
- `RemoteServer`'s limits and the Qt transport's connection, size and rate
  limits are off until configured, and `morph::net` has no TLS and none of those
  transport limits;
- `tlsInsecureNoVerify()` does not verify the peer;
- a bearer token is not bound to its connection, so a stolen one can be replayed
  until it expires;
- the reference `hmacSha256` is not hardened beyond a constant-time compare;
  inject a vetted `MacFunction` instead.

Reports that a
documented limitation exists are appreciated but are not vulnerabilities; a
way to make one of them *worse than documented* is.
