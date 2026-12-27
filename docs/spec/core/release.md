# Application releases

A client and a server that speak the same protocol may still be of releases of the application that cannot work
together: the actions, the meaning of a member or what the server expects of its database moved on. This page is how the
two state their releases to each other as they connect, and how a pair that may not talk is refused with a code the
client can word.

| Header | What it holds |
|---|---|
| `include/morph/core/release.hpp` | `Release`, `Version`, `Peer`, `Policy`, `Agreement`, the refusal codes |
| `include/morph/core/wire.hpp` | what `"hello"` and its reply carry: `HelloOffer::release`, `ProtocolRange::release`, `helloClient`, `helloRelease`, `judgeServer` |
| `include/morph/testing/release_pair.hpp` | `connectReleases`, for a test of two releases |

It says nothing about the protocol version ([`wire.md`](wire.md#protocol-version-negotiation)), which is morph's.

## What each side states

An `Agreement` is a side's own `Release{application, version}` and the `Policy` it holds the other side to. Without one
a side states nothing and checks nothing.

| Side | Where it is set | Where it is stated |
|---|---|---|
| server | `ServerConfig::release` | the `"hello"` reply |
| client over a socket | `net::SocketBackend::Config::release`, `QtWebSocketBackend::Config::release` | the `"hello"` request of every connect |
| client of a UI service | `HelloRequest::release`, `client::RemoteSource`'s `release` | the `ui-hello` request; the bundle's application and version are in its reply |
| UI service | the bundle's `ApplicationInfo`, `UiService::acceptClients` | the `ui-hello` reply |

`RemoteSource` states its release in both exchanges, with `serverScreens` set: the screens it shows are of the server's
release whatever its own is. The generic client states none.

The members are additive. A peer that predates them ignores them, and is itself one that states no release.

## Policies

| Policy | Accepts |
|---|---|
| `any()`, the default | every peer |
| `exact()` | the same version, byte for byte |
| `sameMinor()` | the same major and minor number |
| `atLeast(version)` | that version and every later one |
| `custom(rule)` | what the application's rule returns no refusal for |

- A version is one to three numbers joined by points, an optional `-` with a pre-release tag and an optional `+` with a
  build tag, which is ignored. A number left out is 0, so `4.2` and `4.2.0` rank the same. A pre-release ranks before
  its release, and two of one release by their tags' parts, numbers by value and before words.
- A version that cannot be read is refused by `sameMinor` and `atLeast`. `atLeast` itself throws
  `std::invalid_argument` for one.
- Every policy but `any` and `custom` refuses a peer of another application, whatever its version.
- They also refuse a peer that states no release, since a build older than the statement is one of them, unless
  `acceptUnstated()` was called on the policy.
- A `custom` rule is asked about every peer and is told all of it: the side it is on, the release or none, and whether
  the client shows the server's screens (`Peer::serverScreens`), for a rule that may be looser then. One that throws
  refuses the peer (`morph.release.unchecked`) and is logged. It runs on the server's strand or the client transport's
  thread and must not block.

## The refusal

A refusal is a `model::ActionRefusal` ([`../ui/refusals.md`](../ui/refusals.md)), so the client's catalogue words it.

| Code | Means | Arguments |
|---|---|---|
| `morph.release.clientVersion` | the server does not accept the client's version | `client`, `server`, `required`, `rule` |
| `morph.release.serverVersion` | the client does not accept the server's version | the same |
| `morph.release.application` | they are of different applications | `client`, `server`: the application ids |
| `morph.release.unstated` | the peer states no release | `client`, `server`, `required` |
| `morph.release.unchecked` | the application's rule threw | `client`, `server` |

`client` and `server` are the two versions, empty for one not stated. `required` is the version the rule asks for and
`rule` is `exact`, `sameMinor` or `minimum`.

## What a refused pair may do

**At the server.** A `"hello"` whose release is refused is answered `err` with the refusal, and so is every other
message on that connection, without reaching a model, until a later `"hello"` on it is accepted. Another connection is
not touched. A connection that sends no `"hello"` is served unchecked.

**This is no access control.** A client states what it likes, or nothing. The check tells an honest client to update; who
may do what stays with the authorizer.

**At the client** (`ProtocolClient`). While a release is configured, calls made before the `"hello"` reply wait for it,
so none reaches a server the client would refuse. When either side refuses:

- every call waiting, and every later call on the connection, fails with the `ActionRefusal`;
- the connection stays up and nothing is retried on it;
- the next connection is judged anew, so a client that reconnects to an updated server goes on by itself.

A server that does not know `"hello"` states no release, and is judged so.

`helloOnConnect = false` sends no `"hello"`, so nothing is stated or checked until `negotiateProtocolVersion`, whose
completion then fails with the refusal.

**At a UI client.** `UiClient` ends `open` with a `ConnectError` of kind `Refused` whose `refusal` holds the code and
arguments, whichever side refused and in whichever exchange. There is no bundle then, so the words are the client's own;
`message` is the English sentence for a log.

## Testing

`morph::testing::connectReleases(client, server)` makes the exchange of a real connect between a client and a server
with the two agreements given, and returns the refusal or nothing:

```cpp
auto const refused = connectReleases(old, current);
REQUIRE(refused);
CHECK(refused->code() == morph::release::kClientVersion);
```
