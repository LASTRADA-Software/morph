// Emscripten's getenv sees a fixed set of variables, not Node's environment. The harness reads MORPH_BENCH_OUT,
// MORPH_BENCH_RUN, MORPH_BENCH_COMMIT and MORPH_BENCH_HOST, so the program is started with Node's environment copied in.
Module['preRun'] = Module['preRun'] || [];
Module['preRun'].push(function () {
  if (typeof process !== 'undefined' && process.env) {
    Object.assign(ENV, process.env);
  }
});
