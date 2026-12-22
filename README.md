# morph

**Write your business logic as plain C++. Call it from any UI. Run it anywhere.**

morph is a typed, asynchronous bridge between a UI and its models, in C++23. It
does the threading, serialisation and transport. You write neither locks nor
protocol code, and the call looks the same whether the model lives in this
process or on a server.

[Tutorial](docs/GETTING-STARTED.md) ·
[Architecture](docs/ARCHITECTURE.md) ·
[API reference](https://lastrada-software.github.io/morph/)

## In one example

```cpp
// A model is a plain, single-threaded type.
struct Double { int x = 0; };
struct Calculator {
    int execute(const Double& a) { return a.x * 2; }
};
BRIDGE_REGISTER_MODEL (Calculator,         "Calculator")
BRIDGE_REGISTER_ACTION(Calculator, Double, "Double")

// The UI calls it, and gets the answer back on the UI thread.
morph::exec::ThreadPoolExecutor pool{4};
morph::exec::MainThreadExecutor ui;
morph::bridge::Bridge bridge{std::make_unique<morph::backend::LocalBackend>(pool), ui};
morph::bridge::BridgeHandler<Calculator> calc{bridge, &ui};

calc.execute(Double{21})
    .then   ([](int result)           { /* 42 */ })
    .onError([](std::exception_ptr e) { /* also on the UI thread */ });
```

Moving the model to a server means giving `Bridge` a remote backend. The model
and the call stay as they are
([what does differ](docs/spec/core/locality.md)).

## What you get

- **No locks in models.** Each instance runs one action at a time; different
  models run in parallel.
- **Screens served as data.** One generic client renders a server's JSON screens
  in Qt Quick, a terminal or the browser, and
  [keeps them current](docs/KEEPING-SCREENS-CURRENT.md) after every action.
- **Forms from your types.** Units, bounds, choices and required fields come
  from the action itself.
- **Exact values.** Decimal fractions, and units checked at compile time:
  kg + m³ does not compile.
- **Ready for real use.** Offline queues, an action journal with undo, shared
  instances, authorization hooks and coroutines, each opt-in.

## Build

```sh
cmake --preset clang-release
cmake --build build/clang-release --target morph_core_tests
./build/clang-release/tests/morph_core_tests
```

In your own project: `find_package(morph CONFIG REQUIRED)`, then link
`morph::morph`. Windows, Qt, dependencies and options are in
[`docs/BUILDING.md`](docs/BUILDING.md).

## Explore

- [`examples/bookmarks`](examples/bookmarks): the small, complete app. Start here.
- [`examples/lims`](examples/lims): a large app with units, workflows and an audit trail.
- [`docs/spec/`](docs/spec/README.md): the design of every subsystem.
- [`CONTRIBUTING.md`](CONTRIBUTING.md): how to change morph.

## Before you ship

morph is `0.1.0`, with [no stability promise before 1.0](docs/spec/VERSIONING.md).
**Security is opt-in:** there is no built-in authentication, and the default
authorizer allows everything. Read [`docs/spec/security.md`](docs/spec/security.md)
before exposing a server.

## License

[Apache-2.0](LICENSE)
