# Changelog

## 1.0.5 (2026-12-26)

Patch release on top of 1.0.4. Every valid MKOD 1.0-1.0.4 program compiles to
the same output with both backends; the new words are contextual and a user
type or function still wins over a library one. This release closes the
outstanding stage-0 debts: literal braces in strings, line continuation,
function overloads (`print_line` for every printable value), the full set of
math functions, checked enum <-> number conversions, `std.file` (45th module)
and a safety test for string release through `ptr u8` aliases.

### Added

- **`{{` and `}}` in string literals always produce braces.** `"a{{3}}"` is the
  regex `a{3}` and `"{x} {{y}}"` interpolates only `x`. Previously a doubled
  brace in a string that also interpolated was read as an interpolation start.
- **A newline after a binary operator continues the expression.** A line that
  ends with `+ - * / % & | ^ << >> && || and or == != < <= > >= is = += -= ... ,
  ? -> .` continues on the next line; the indentation of the continuation line
  is ignored (it neither opens nor closes a block).
- **Function overloads.** One name may be declared several times in a module
  with different parameter types; a call picks the best match by argument type
  (exact match beats an implicit conversion). An unmatched or ambiguous call is
  `MK3012` with the candidate list, two identical signatures are `MK3014`, and
  an overloaded name cannot be used as a function value. `SemaResult::funcByDecl`
  keeps both backends on the right overload.
- **`std.io.print_line` for every printable value**: `print_line()` (empty
  line), `print_line(i32)`, `print_line(i64)`, `print_line(f32)`,
  `print_line(f64)`, `print_line(bool)`, `print_line(char)` and the existing
  `print_line(str / ptr u8)`.
- **`std.math` is complete**: `sin cos tan asin acos atan atan2 sinh cosh tanh
  deg2rad rad2deg sqrt cbrt pow exp log log2 log10 hypot floor ceil round trunc
  fmod is_nan is_inf`, `abs` / `min` / `max` overloads for `i32`, `i64` and
  `f64`, and the `TAU` constant. The functions live in the runtime
  (`rt_math.cpp`), so the native backend supports them too; the old
  `include "math.h"` extern block is gone.
- **Checked `enum <-> number` conversions.** `e as i32` / `e as i64` yields the
  variant value; `n as Color` checks that `n` is one of the variant values and
  panics with `invalid value <n> for enum '<Name>'` (same message and source
  location in both backends) otherwise. `f64 as Enum` stays `MK3022`.
- **`std.file` (45th module): read and write a file in parts.** `File` with
  `is_open read_text read_line read_all read_bytes write write_line write_bytes
  seek seek_from tell size flush eof failed close`, and `open(path, mode)`,
  `open_read`, `open_write`, `open_append`, `copy_parts`. Paths are UTF-8
  (converted to UTF-16), handles are C `FILE*` values from `rt_file.cpp`.
- **String release safety tests** (`tests/std/str_escape_test.mkod`): a string
  aliased through `ptr u8`, `char_at`, a struct field, a call argument or a
  return keeps its storage alive across later allocations.
- **Generic functions (stage 1).** `fn max_of<T>(a: T, b: T) -> T` declares a
  type parameter list after the name; the type arguments are inferred from the
  call arguments and every distinct set is monomorphized once (body cloned,
  types substituted, emitted as an ordinary function with a mangled name in
  both backends). Uninferable type parameter is MK3019, a generic used as a
  value is MK3020, a generic clashing with another declaration is MK3014. LSP
  signature help shows the type parameters. Test: `tests/std/generics_test.mkod`
  (`mkod_both_generics`), `Sema.MonomorphizesGenericFunctions`.
- **Interfaces, `impl` blocks and dynamic dispatch (stage 2).** `interface Shape:`
  declares method signatures, `impl Shape for Circle:` defines them as ordinary
  methods of the struct, and a struct converts implicitly to an interface it
  implements. An interface value is a `{data, tag}` pair; a method call on it
  dispatches on the tag to the implementing struct's method in both backends
  (native: a compare chain over the tag; MSVC: a generated dispatcher per
  interface method). Diagnostics MK3036 (missing method), MK3038 (signature
  mismatch), MK3039 (not an interface), MK3040 (not a struct). Test:
  `tests/std/interface_test.mkod` (`mkod_both_interfaces`),
  `Sema.ChecksInterfaceImpls`.
- **`match` as an expression (stage 3).** `let n = match x: case 1: 10
  default: 20` and `return match code: ...` evaluate to a value; all arms share
  the first arm's type, exhaustiveness is checked as for the statement form.
  Both backends: native fills a result slot per arm, MSVC wraps the arms in an
  immediately invoked lambda. Test: `tests/std/match_expr_test.mkod`
  (`mkod_both_match_expr`), `Sema.ChecksMatchExpressions`.
- **Enums with payloads and payload patterns (stage 3b).** A variant may carry
  values: `enum Shape: Point / Circle(f64) / Rect(w: f64, h: f64)`.
  `Shape.Circle(2.0)` constructs a value, `Shape.Point` stays a plain variant,
  and `match` destructures the data:

  ```mkod
  fn area(s: Shape) -> f64:
      return match s:
          case Shape.Point: 0.0
          case Shape.Circle(r): 3.0 * r * r
          case Shape.Rect(w, h): w * h
  ```

  `case Circle(r):` (the enum is inferred from the matched value) and `_` to
  ignore a value also work; a bare name without parentheses is still a binding,
  so a payloadless variant keeps the qualified form `Shape.Point`. Payload enum
  values keep value semantics (copy on assignment) and can be stored in a local,
  a struct field, an array or an `Option<T>`. Diagnostics: MK2041 (a payload
  pattern needs a name or `_`), MK3047 (variant arity, or a variant used as a
  value / a value called as a constructor), MK3048 (a pattern binds a different
  number of values than the variant carries), MK3049 (`==`, `!=`, `is` and `as`
  are not defined for an enum with data - use `match`); exhaustiveness (MK3026)
  counts payload variants. Native stores a tagged heap block, the C++ backend a
  `struct { int tag; ... }`. Test: `tests/std/enum_payload_test.mkod`
  (`mkod_both_enum_payload`, native and MSVC output identical), unit tests
  `Parser.EnumVariantPayloads`, `Parser.PayloadPatterns`,
  `Parser.ErrorPayloadPatternBinding`, `Sema.AcceptsPayloadEnums`,
  `Sema.RejectsPayloadEnumMisuse`.
- **`defer` (stage 4).** `defer <call or assignment>` runs when the enclosing
  block is left - at its end, on `return` and on `break`/`continue` - last
  deferred first. Native runs the deferred statement on each exit path, the
  C++ backend emits a RAII guard (`mkod::DeferGuard`). `defer` stays usable as
  an identifier. Test: `tests/std/defer_test.mkod` (`mkod_both_defer`),
  `Sema.ChecksDefer`.
- **`Option<T>` / `Result<T, E>` / `?` (stage 4).** Built-in generic value
  types with `Some`/`None`/`Ok`/`Err`, the methods `is_some`, `is_none`,
  `unwrap`, `unwrap_or`, `is_ok`, `is_err`, `unwrap_err` and `expr?`
  propagation (diagnostics MK3042-MK3046). Native uses a 2/3-slot heap block,
  the C++ backend `mkod::Option<T>` / `mkod::Result<T, E>`. Test:
  `tests/std/option_result_test.mkod` (`mkod_both_option_result`),
  `Sema.ChecksOptionResult`. Generic user types, payload enums and pattern
  matching on Option/Result are still not part of 1.0.5.
- **Lambdas and capturing closures (stage 5).** `fn(a: i32) -> i32: a * 2` is a
  lambda expression; the indented block body (`fn(a: i32) -> i32:` followed by a
  block) is the long form, and a malformed lambda is `MK2013`. A closure is the
  fat value `{code, env}`: the native backend keeps it in a 16-byte heap block
  and passes the environment in `R10`, the C++ backend emits `mkod::Fn<R, A...>`.
  A named function uses the same representation (a closure with a null
  environment). Captured variables are copied by value into the environment;
  a nested lambda forwards the outer captures, a lambda inside a method captures
  `self`, and a captured variable stays writable (the write lands in the
  closure's own copy). Any expression of function type is callable: `fs[0](9)`,
  a struct field closure, `make_adder(5)(1)`, `level()(2)`. Calling a null
  function value panics with the source location in both backends. An
  `extern "C"` parameter of function type keeps the plain C function-pointer ABI:
  only a named function can cross that boundary (a closure with captures panics
  with the same message in both backends), and a lambda written directly as the
  argument is `MK3050`. Test: `tests/std/closure_test.mkod`
  (`mkod_both_closure`), unit tests `Sema.ChecksClosures`,
  `Sema.RejectsLambdaInExternFunctionPointer`, `Parser.LambdaExpressions`,
  `Parser.ErrorLambdaSyntax`.
- **Strict ownership and borrowing checks, `markk --strict` (stage 6).** A new
  opt-in flag (`SemaOptions::strict`, `compiler/sema/sema_ownership.cpp`) runs a
  forward pass over an already checked body and rejects three things; without
  the flag nothing is reported and every existing program is unchanged. MKOD
  keeps value semantics, so the checks never change what a program means.
  `MK3060`: the address of a local escapes the function (`return &x`, storing
  `&x` into a global / a pointer-reached field / a `new` object, or capturing it
  in a closure). `MK3061`: use after `delete` (a read, a second `delete` or a
  compound assignment; assigning to the name clears the mark, a branch only
  counts when every path deleted it, and `defer delete x` with later uses of `x`
  in the body stays valid). `MK3062`: one call borrowing the same variable twice
  (`merge(x, x)` where two parameters are `ref T`). The option also lives in
  `mkod.json` (`"strict": true`; a non-boolean value is MK6009) and in the
  language server (`initializationOptions.strict`, the
  `workspace/didChangeConfiguration` setting `settings.markk.strict`, or the
  project's `mkod.json`). `markk check` without a file now reads `mkod.json`
  too. Test: `tests/integration/test_strict_ownership.ps1`
  (`mkod_strict_ownership`, the four sources are rejected with `--strict` and
  accepted without it, plus the project-file cases),
  `tests/integration/test_lsp.ps1` (strict diagnostics on and off),
  `Sema.ChecksStrictOwnership` (27 checks).
- **Separate compilation with a per-module cache (stage 7).** A module dependency
  graph gives every module a fingerprint: a hash of its own source plus the
  fingerprint of every module it imports, mixed with the compiler version, the
  backend and the build mode
  (`compiler/modules/module_graph.{hpp,cpp}`). `markk build --backend msvc` now
  compiles each module of the graph as its own translation unit
  (`generateCppUnit`: the shared declarations plus the definitions of that
  module) into `<cache>/mods/<module>@<fingerprint>.obj` with `cl /c`, reuses the
  object of every unchanged module, and links the objects with `link.exe`. Only
  the modules that changed are handed to the compiler again; the stale units of
  earlier fingerprints are pruned. Interface dispatchers, the entry point and
  monomorphized generic instances live in the root module's unit (their code
  depends on the whole program). The native backend still compiles the program in
  one pass and now keys its cache on the same module graph. `markk build -v`
  prints the module fingerprints and
  `incremental: compiled N of M module unit(s), reused K cached object(s)`.
  Test: `tests/integration/test_incremental.ps1` (`mkod_incremental`), unit
  tests `Codegen.EmitsPerModuleUnits`, `Codegen.ModuleGraphFingerprints`.
- **`markk check` without a file uses `mkod.json`** like `build` and `run` do.
- **`async fn` and `await` (stage 8).** A function or method may be declared
  `async fn`; `await <expr>` takes the value of a task. Tasks are *eager* in this
  stage: calling an `async fn` runs its body and `await` is where the value is
  taken, so `await f(x)` has the type of `f(x)` and the program behaves the same
  on both backends (`await` compiles to its operand; there is no suspension point
  and no event loop yet). `await` is allowed inside an `async fn` or `main`
  (MK3070 elsewhere), it needs a value (MK3071 when the operand returns nothing),
  and `main` cannot be `async` (MK4008). `async` and `await` stay contextual
  words: `async` is a modifier only in front of `fn`, and `await` is the operator
  only when a value starts right after it. Test: `tests/std/async_test.mkod`
  (`mkod_both_async`), unit tests `Sema.ChecksAsyncAwait`,
  `Sema.RejectsAwaitOutsideAsync`.

### Fixed

- **`p[i]` on a `ptr T` parameter crashed the native backend.** The element
  offset was computed by multiplying the *base pointer* by the element size
  instead of the index (`p * 4 + i`), so passing an array variable to a
  `ptr i32` parameter (`sum_array(xs, n)` with `xs[i]` in the callee) read a
  wild address and the process died with an access violation while the MSVC
  backend printed the right answer. The native backend now scales the index, so
  `p[i]` read and write agree with the C++ backend for `i32`, `i64`, `f64` and
  the 1/2/4-byte element kinds. New both-backend test
  `tests/std/ptr_index_test.mkod` (`mkod_both_ptr_index`).
- **The MSVC backend rejected the out-parameter idiom on `let` locals.** It
  emitted `const` for `let` bindings, so `&x` was a `const T*` and a `ptr T`
  parameter did not compile, and a write through a `const_cast` of a `const`
  scalar was constant-folded away. `let` locals are no longer emitted `const`
  (the checker already rejects assignment to a `let` binding); `tests/std/ptr_local_test.mkod`
  (`mkod_both_ptr_local`) pins it down.

- **The native backend compared `str` results as unsigned 32-bit numbers.**
  `mk_nat_str_cmp` returns `int32_t` in `EAX`, and writing a 32-bit register
  zero-extends the upper half, so a `-1` result read as `+4294967295` and
  `"apple" > "banana"` answered `true` (while the MSVC backend answered
  `false`). The result is now sign-extended before the comparison, so `<`, `<=`,
  `>`, `>=` on `str` agree between both backends.
- `std.io.print_line(char)` prints the UTF-8 encoding of the code point.
- The MSVC backend accepts `&xs` on a dynamic array parameter (it is a
  `const std::vector<T>&`, the pointer used to be const and rejected by `ptr`
  out-parameters).

### Not in this release

Still missing from 1.0.5: suspension points and an event loop for `async`/`await`
(tasks are eager, see above), per-module re-analysis in the language server.
Payload
*value* patterns (`case Circle(2.0):`) and generic payloads (`enum Tree<T>`) are
not part of 1.0.5 either. `Option<T>` / `Result<T, E>` are built-in types here:
pattern matching on them, `==` and user-defined generic structs are not part of
1.0.5. The native backend still leaks a string temporary that is never bound to
a local (`("a" + "b").len()`); bound locals are released, and `Option` /
`Result` / payload-enum blocks are not freed.

## 1.0.4 (2026-12-24)

Feature and performance release for MKOD 1.0/1.0.1/1.0.2/1.0.3. Backwards
compatible: every valid MKOD 1.0.3 program still compiles and runs with both
backends, and no new syntax is added. The standard library gains real console,
keyboard and mouse input, a few desktop extras and the 44th module
(`std.devices`, XInput gamepads); the native x64 backend gets a round of
code-generation work that removes the "runtime call per operation" cost from
arrays, string concatenation, division and small function calls.

### Added

- **Console and keyboard input (`std.io`, `std.term`)**. `std.io`:
  `read_line()`, `input(prompt)`, `input_closed()`, `try_read_i32(&out)`,
  `try_read_i64(&out)`, `try_read_f64(&out)`, `read_password(prompt)`,
  `ask_yes_no(prompt)`, `flush()`. On a real console the line is read with
  `ReadConsoleW`, so Cyrillic and other Unicode text typed in the console
  arrives as UTF-8; with redirected stdin (file or pipe) the byte stream is
  used and end of input never blocks (`read_line()` returns `""`,
  `input_closed()` becomes true). `std.term`: `read_key()` (no Enter needed;
  a printable key returns its Unicode code point, a special key one of the new
  `KEY_NONE=0`, `KEY_UP=-1` ... `KEY_F12=-26` constants, `KEY_NONE` at end of
  input), `key_pressed()`, and the polled state `is_key_down(key)`,
  `mouse_x()`, `mouse_y()`, `mouse_button_down(button)` with
  `MOUSE_LEFT=0`, `MOUSE_RIGHT=1`, `MOUSE_MIDDLE=2`.
- **`std.devices` (44th module): XInput gamepads.** `xinput_available()`,
  `gamepad_connected(i)`, `gamepad_count()`, `gamepad_state(i)` (`GamepadState`
  with `pressed(button)`, `stick_moved()`, `trigger_pressed()`),
  `gamepad_vibrate(i, left, right)`, `gamepad_battery(i)`, `gamepad_info(i)`,
  `apply_deadzone(value, deadzone)`, `devices_report()`, the `MAX_GAMEPADS`,
  `TRIGGER_MAX`, `STICK_MAX`, `MOTOR_MAX`, `STICK_DEADZONE`,
  `TRIGGER_DEADZONE`, `BUTTON_*` and `BATTERY_*` constants. XInput is loaded at
  run time only (`xinput1_4.dll` -> `xinput1_3.dll` -> `xinput9_1_0.dll`), so a
  program that never touches a gamepad does not depend on the DLL and a machine
  without any of them still runs.
- **Desktop extras**: `std.term.set_window_title(text)` /
  `window_title()`, `std.term.progress_bar(done, total, width)` /
  `progress(...)`, `std.browser.open_url(url)` / `is_web_url(url)`,
  `std.system.notify(title, text)`, `std.zip.zip_folder(folder, zip)` /
  `zip_folder_ex(folder, zip, level)`, `std.graphics.capture_screen()` /
  `screenshot(path)`, `std.websocket.connect_ex(url, headers)`.
- **Examples**: `examples/guess_number.mkod` (interactive, uses `read_line`,
  `try_read_i32`, `ask_yes_no`) and `examples/calculator.mkod`.
- **Tests**: `tests/std/io_input_test.mkod` (redirected stdin as a file and as a
  pipe), `tests/std/io_key_test.mkod`, `tests/std/term_poll_test.mkod`,
  `tests/std/term_progress_test.mkod`, `tests/std/p2_desktop_test.mkod`,
  `tests/std/devices_test.mkod`, `tests/system/zip_folder_test.mkod`,
  `tests/web/websocket_headers_test.mkod`. They are registered through the new
  `mkod_add_both_test` helper, which builds every feature test with
  `--backend=native` **and** `--backend=msvc` and compares the output byte for
  byte.

### Performance

`scripts/perf.ps1` (`tests/perf/`, Release x64, 5 runs, median internal µs;
`wall` is the process time measured by the script). The 1.0.3 column was
measured on the same machine right before this round (`git tag before-memory`),
so the two columns are comparable; the MSVC column is from the 1.0.4 run.

| Benchmark (native) | 1.0.3 | 1.0.4 | 1.0.4 MSVC | 1.0.4 vs 1.0.3 |
| --- | ---: | ---: | ---: | ---: |
| array sum ×2M (`array_sum_us`) | 9 904 | 2 964 | 791 | 3.3× |
| compare + `len()` ×100k (`cmp_len_us`) | 998 | 808 | 307 | 1.2× |
| tight loop ×5M (`loop_us`) | 12 804 | 9 265 | 3 999 | 1.4× |
| `"x = {i}"` ×100k (`interp_us`) | 2 903 | 2 134 | 1 462 | 1.4× |
| `"x = {f64}"` ×100k (`interp_f64_us`) | 9 343 | 8 175 | 13 131 | 1.1× |
| str calls ×100k (`calls_us`) | 10 776 | 9 211 | 1 461 | 1.2× |
| `text = text + "abc"` ×10k (`concat_us`) | 52 087 | 100 | 2 616 | 521× |
| `std.sb` 10k appends (`concat_sb_us`) | 290 | 235 | 68 | 1.2× |
| `print_line` ×100k to a file (`print_us`) | 29 029 | 21 206 | 22 407 | 1.4× |
| `fib(30)` (`recursion_us`) | 6 190 | 5 770 | 4 789 | 1.1× |
| 1 MB split / join / replace (`*_us`) | 2 768 / 1 816 / 1 260 | 2 262 / 1 310 / 1 501 | 1 452 / 1 217 / 1 767 | 1.2× / 1.4× / 0.8× |
| 1 MB `find` (`find_us`) | 1 | 1 | 0 | - |
| `bench_string_ops` wall (setup `+=` loop) | 3 846 ms | 21.9 ms | 21.0 ms | 175× |
| hello start (wall) | 18.0 ms | 14.2 ms | 13.4 ms | 1.3× |

What changed (each item is its own commit and was built, tested with the full
`ctest` suite and measured on its own):

- **(a) array element access in machine code**: `a[i]` for the numeric element
  kinds is a bounds check and a load emitted inline (MSVC `std::vector` layout:
  `_Myfirst` at +0, `_Mylast` at +8); only a null array or an index outside
  `[0, len)` calls `mk_nat_arr_get_at`, which still reports the panic with its
  source location.
- **(b) no entry clone for a read-only `str` parameter**: `ParamWriteScan` walks
  the body once; a parameter that is never written (`s = ...`, `s[i] = ...`,
  `&s`, shadowing) and never returned is shared with the caller instead of
  being cloned at function entry.
- **(c) `s += x` / `s = s + x` append in place**: a local `str` binding already
  owns its `std::string` object, so the concat object that used to be built and
  copied into it (and leaked) is gone; the right-hand side must not mention `s`
  itself.
- **(d) 32-bit division**: `/` and `%` on 32-bit operands use `cdq` + `idiv r32d`
  (or `xor edx,edx` + `div r32d` for `u32`); 64-bit operands keep `idiv r64`.
- **(e) string release**: `mk_nat_str_release` destroys a `std::string` and
  returns the slot to the per-thread pool; `compileBlock` releases the `str`
  bindings of a block that `StrLocalEscapeScan` proves are only read. A binding
  that is passed to a function, assigned somewhere, returned, address-taken, used
  with `c_str()`/`char_at()` (a raw `ptr u8` into the buffer) or shadowed keeps
  its object, exactly as before.
- **(f) constant folding**: an operation on two literals is computed at compile
  time and emitted as one constant (`1 + 2 + 3` folds completely; `"ab" + "cd"`
  folds to one literal); a literal `bool` condition emits no code at all.
  Division by zero and `INT64_MIN / -1` keep going to the runtime panic.
- **(g) tiny function inlining**: a function whose body is exactly one
  `return <expr>`, with scalar parameters (or `str` parameters the body only
  reads) and a non-float/array/struct result, is expanded at the call site.

### Known limitations

- **Locals are not kept in registers inside loops** (the planned "locals in
  registers in loops" item of the native list): every local still lives in its
  `[rbp-offset]` slot, so a tight loop pays a load and a store per variable.
  `loop_us` is 9 265 vs 3 999 for MSVC and `array_sum_us` 2 964 vs 791. A
  register allocator (or even a loop-scoped register cache) changes the whole
  frame layout and the call alignment bookkeeping; it was left for a later
  release rather than risked as a late change.
- **Short strings are already handled by `std::string`**: MSVC stores up to 15
  characters inside the object, and the pool allocates the object itself, so a
  short string needs no heap allocation (that is why the 1.0.2 pool exists).
  Nothing to change here; the remaining string cost is the call overhead of the
  runtime helpers (`cmp_len_us` 808 vs 307).
- `[str]` element access and `a[i] = v` still go through `mk_nat_arr_get_at` /
  `mk_nat_arr_set_at` (an element is a `std::string` object, not a machine
  word), and a `str` parameter that the body writes is still cloned at entry.
- `%` and `/` on 32-bit operands now use the 32-bit form, which traps on
  `INT32_MIN / -1` (the 64-bit form wrapped instead). No MKOD program in the
  test suite depends on the wrapped result.
- Polled input (`is_key_down`, `mouse_button_down`) cannot be pressed by an
  automated test: `term_poll_test` asserts the deterministic part (unknown codes
  are never down, `65` and `97` are the same key, `KEY_UP` polls the same
  virtual key as `38`, only buttons 0/1/2 are accepted, the cursor is inside the
  screen or `-1` without a desktop). Holding a real key or button is UNVERIFIED
  by hand, as are console-typed Cyrillic text through `ReadConsoleW`, the
  `read_password` echo restore and `read_key` special keys.
- A gamepad was not attached while testing `std.devices`: the connected-device
  paths (`gamepad_state`, `gamepad_vibrate`, `gamepad_battery`, `gamepad_info`)
  are covered only by their rejection paths.
- `notify()`, `open_url()` and `screenshot()` are exercised on their rejection
  paths in ctest; the visible balloon, the browser window and the PNG are
  UNVERIFIED by hand. `wss://` still uses the OS TLS stack through WinHTTP and
  is not covered by the automated tests.
- `std.zip` Zip64 archives written by other tools with data descriptors are
  read on a best-effort basis (documented in `std.zip`).

## 1.0.3 (2026-12-22)

Feature release for MKOD 1.0/1.0.1/1.0.2. Backwards compatible: every valid MKOD
1.0.2 program still compiles and runs with both backends, and no new syntax is
added. The standard library gains real implementations where 1.0.2 had gaps
(`std.compress`, `std.zip`, `std.websocket`, `std.regex`, `std.fs`, `std.json`,
`std.http`, `std.strings`, `std.collections`), the compiler gains warnings, a
project file, templates and a folder formatter, and the native backend gets
another round of code-generation fixes.

### Fixed

- **`std.regex` was a thin `std::regex` wrapper with ECMAScript limits.** It is
  now an own engine (pattern -> AST -> bytecode -> explicit-stack backtracking
  VM with capture/guard slots, an undo trail and a step limit), so a
  pathological pattern stops at the step limit instead of taking exponential
  time. Lookahead `(?=...)`/`(?!...)`, lookbehind `(?<=...)`/`(?<!...)`,
  inline and scoped flags `(?imsxu)` / `(?imsxu:...)`, `\xHH`, `\uHHHH`,
  `\u{...}`, `\Q...\E`, `\A`, `\z`, `\Z`, POSIX classes (`[[:alpha:]]`,
  `[[:^digit:]]`), named groups (`(?<n>...)`, `(?P<n>...)`, `\k<n>`) and
  `\p{...}`/`\P{...}` properties and scripts now work.
- **`std.zip` could not read or write Zip64 archives and lived inside
  `rt_p2.cpp`.** `rt_zip.cpp` is now its own translation unit: Zip64 (66000
  entries tested), archive and entry comments, DOS time, duplicate names, path
  traversal rejection and configurable limits.
- **`std.compress` produced stored blocks only at level 0-1 and fixed Huffman
  beyond that.** `rt_deflate.cpp` was rewritten with lazy LZ77 matching,
  dynamic/fixed/stored block selection, code-length RLE headers, a compression
  ratio guard and gzip `FNAME`/`MTIME`; levels 0-9 are verified against
  Python's `zlib` (raw/zlib/gzip, 9 payload shapes from empty to 1 MB).
- **`std.websocket` was a client only.** The server side is implemented
  (`WebSocketServer`, `WebSocket.upgrade_request` / `upgrade_stream`,
  subprotocol selection, fragmentation, ping/pong counting, `1009` message
  size limit, graceful close that drains before `closesocket` so close frames
  are not lost to a TCP reset).
- **`scripts/parity.ps1` failed on the deliberately invalid fixture
  `tests/integration/suggest_bad.mkod`** although its own header says such
  fixtures are skipped. `*_bad.mkod` files are now skipped and parity is back to
  all checks passing.
- **Native backend `*p` load bug** (carried over from the 1.0.2 notes) and the
  remaining string-origin holes are covered by the new parity run.

### Added

- **`std.compress`**: `deflate_level`, `zlib_compress_level`,
  `gzip_compress_ex` / `gzip_compress_level`, `*_limited` variants,
  `set_max_ratio` / `max_ratio`, `compress_file`, `decompress_file`,
  `last_error`.
- **`std.zip`**: `add_text_level` / `add_bytes_level` / `add_file`,
  `set_comment`, `entry_size` / `entry_crc` / `entry_time`, `archive_comment`,
  `is_zip64`, `set_code_page`, `set_limits_ex`, `name_count`, `last_error`.
- **`std.websocket`**: `WebSocketServer` (`listen`, `port`, `close`, `accept`,
  `accept_socket`, `accept_request`, `select_protocol`), `pong_count`,
  `stop_on_pong`, `close_code`, `close_reason`, `ping_wait`, `set_max_message`,
  `is_open`, `connect_ex` (extra headers), `send_fragment`, `last_error`.
- **`std.regex`**: `Regex.create_ex` / `flags` / `flag_string` / `has_flag` /
  `group_index` / `group_name` / `group_names` / `group` / `group_at` /
  `find_all` / `split` / `replace` / `replace_all`, the `*_ex` free functions
  (`matches_ex`, `contains_ex`, `find_all_ex`, `split_ex`, `replace_ex`,
  `replace_all_ex`) and `${name}` / `$<name>` replacement references.
- **`std.fs`**: `copy_tree`, `temp_file` / `temp_folder`,
  `read_text_limited` / `read_bytes_limited`, `walk` / `walk_dirs` /
  `walk_files`.
- **`std.json`**: `to_pretty_width`, `to_ascii` / `to_pretty_ascii`, `keys`,
  `set_str_at`, `remove`, `remove_at`, `last_error` / `error_pos` /
  `parse_error`.
- **`std.http`**: `HttpRequest.headers_text`, `HttpResponse.header_count` /
  `header_line` / `headers_text`, `request_ex` (maximum body),
  `request_full` (redirects), `download` / `download_request` (streaming).
- **`std.strings`**: `count_occurrences`, `last_index_of`, `capitalize`,
  `split_whitespace`, `truncate`, `ellipsis`, `strip_prefix` / `strip_suffix`,
  `pad_left_with` / `pad_right_with`, `is_digits`, `is_blank`.
- **`std.collections`**: `merge_*_map`, `fill_*`, `index_of_*`, `contains_*`,
  `concat_*`, `slice_*`, `StrSet.to_array`, `I64Set.to_array`.
- **Compiler warnings MK7001-MK7004** (unused local, unused import, unreachable
  code after `return`/`break`/`continue`): they never stop a build, a name
  starting with `_` silences the unused-local warning, and
  `--warnings-as-errors` turns them into errors.
- **"Did you mean ...?" suggestions** (Levenshtein distance) for MK3003, MK3004,
  MK3008 and MK3018, and the LSP diagnostic range now covers the whole name.
- **Project file `mkod.json`**: entry, output, include folders, backend, link,
  subsystem, icon. `markk build` / `markk run` without arguments use it,
  explicit command-line arguments win, and a broken file is reported as MK6009.
  `markk new` writes one.
- **Templates**: `markk new <name> --template console|gui|http|lib`; every
  template builds and runs in the tests.
- **`markk fmt <dir>`** formats every `.mkod` under a folder, `--check`
  reports instead of writing, and the formatter is idempotent on every example
  and test.
- **VS Code extension 1.0.3** (`mkod.mkod` 1.0.3, `mkod-1.0.3.vsix`):
  - a language client that starts `markk lsp` of the selected compiler version
    through the version dispatcher (`mkod.lsp.enabled`, restart on version or
    setting change, diagnostics in the Problems panel, go to definition,
    references, rename, signature help); errors go to the **MKOD** output
    channel;
  - quick fixes (CodeActionProvider): add `import std.<module>` for MK3003,
    `let` → `var` for MK3005, annotate an empty array for MK3030, and
    "replace with ..." for the "Did you mean ...?" suggestions;
  - CodeLens **Run** / **Build** above `fn main` and **Test** above test files
    and `fn test_*`;
  - clickable panic locations: a terminal link provider plus the `$mkod-panic`
    problem matcher turn `at file.mkod:12:5 in fn name` into a link;
  - settings `mkod.backend`, `mkod.link`, `mkod.subsystem`,
    `mkod.formatOnSave`, `mkod.includeDirs` (`-I`), used by commands and tasks;
  - **MKOD: Run Doctor** (`markk doctor` into the output channel) and
    **MKOD: Restart Language Server** commands;
  - Test Explorer: run a single test, `SKIP` for exit code 77, failures link to
    the reported line, and the list follows `.mkod` files as they are created
    or deleted;
  - snippets for the new `std.compress`, `std.zip`, `std.websocket` and
    `std.regex` API.
### Changed

- `std.zip`, `std.regex`, `std.websocket` and `std.compress` runtime code moved
  into their own translation units (`rt_zip.cpp`, `rt_regex.cpp`,
  `rt_websocket.cpp`, `rt_deflate.cpp`).
- `tests/std/compress_test.mkod`, `tests/std/regex_test.mkod`,
  `tests/system/zip_test.mkod` and `tests/integration/test_zip_interop.ps1`
  were extended; the new tests `mkod_e2e_websocket_server`,
  `mkod_e2e_std_audit`, `mkod_cli_warnings`, `mkod_cli_suggestions`,
  `mkod_cli_templates` and `mkod_cli_fmt_dir` are wired into CTest.

### Performance

`scripts/perf.ps1` (`tests/perf/`, Release x64, 3 runs, median internal µs;
`wall` is the process time measured by the script). The native backend is a
hand-written x64 emitter, so 1.0.3 only removed work the code generator was
doing for no reason: an lvalue address round-trip for plain local assignments,
a fresh string object per interpolation part, and a push/pop of the loop
variable in every `for`/`while` header. No algorithm was changed.

| Benchmark (native) | 1.0.2 | 1.0.3 | 1.0.3 MSVC | 1.0.3 / MSVC |
| --- | ---: | ---: | ---: | ---: |
| `"x = {i}"` ×100k (`interp_us`) | 7 224 | 2 638 | 1 365 | 1.9× |
| `"x = {f64}"` ×100k (`interp_f64_us`) | 12 600 | 8 267 | 6 440 | 1.3× |
| array sum ×2M (`array_sum_us`) | 18 115 | 8 492 | 738 | 11.5× |
| compare + `len()` ×100k (`cmp_len_us`) | 1 044 | 862 | 285 | 3.0× |
| tight loop ×5M (`loop_us`) | 14 827 | 12 316 | 3 779 | 3.3× |
| str calls ×100k (`calls_us`) | 8 415 | 8 342 | 1 346 | 6.2× |
| `text = text + "abc"` ×10k (`concat_us`) | 46 974 | 46 665 | 2 418 | 19.3× |
| `std.sb` 10k appends (`concat_sb_us`) | 330 | 265 | 63 | 4.2× |
| `print_line` ×100k to a file (`print_us`) | 21 726 | 16 683 | 16 250 | 1.0× |
| `fib(30)` (`recursion_us`) | 5 704 | 5 789 | 3 920 | 1.5× |
| 1 MB split / join / replace (`*_us`) | 3 286 / 1 783 / 1 295 | 2 371 / 1 269 / 923 | 1 306 / 1 270 / 1 653 | 1.8× / 1.0× / 0.6× |
| 1 MB `find` (`find_us`) | 4 | 3 | 0 | - |
| `bench_string_ops` wall (setup `+=` loop) | 3 914 ms | 2 887 ms | 17.5 ms | 165× |
| hello start (wall) | 15.0 ms | 13.8 ms | 11.2 ms | 1.2× |

The benchmarks that are still more than 3× slower than the MSVC backend are
all dominated by a runtime call or an allocation that the native emitter does
not inline; they are listed under Known limitations. MSVC numbers move by up
to 2× between runs on a busy machine (they are compiled C++ with inlined
`std::string`), so each MSVC column is the median of the same run as the
native column next to it.

### Known limitations

- Native code is still 3-20× slower than the MSVC backend on:
  - array element access in a loop (`values[i]` is a `mk_nat_arr_get_at` call
    with a bounds check, not an inlined load);
  - `s = s + "abc"` and `s += "abc"` in a loop: every concatenation allocates a
    new `std::string` from a pool that never frees, so the 16000-iteration
    setup loop of `bench_string_ops` allocates ~8 GB (that, not
    split/join/replace, is what makes it slow);
  - `str` arguments and return values (a `mk_nat_str_clone` per call, required
    by value semantics);
  - `%` and `/` (64-bit `idiv`, no strength reduction for constant divisors).
  Inlining any of these changes the memory model or the ABI contract, so it is
  deferred to 1.0.4 instead of being done as a "safe" micro-optimisation.
- `wss://` still uses the operating system TLS stack through WinHTTP; only
  `ws://127.0.0.1` is covered by the automated tests.
- Zip64 archives written by other tools with data descriptors are read on a
  best-effort basis (documented in `std.zip`).

## 1.0.2 (2026-12-20)

Patch release for MKOD 1.0/1.0.1. Backwards compatible: any valid MKOD 1.0 or
1.0.1 program continues to compile and run with both backends. Both backends
support the complete language and all 43 standard-library modules. New syntax is
not added in this patch.

### Fixed

- **VS Code extension failed to install with `Invalid: VSIX invalid:
  package.json is not a JSON file`.** `extensions/vscode/package.json` and
  `extensions/vscode/extension.vsixmanifest` were saved as UTF-8 with a byte
  order mark. VS Code parses the manifest as strict JSON and rejects a BOM,
  while Node's `JSON.parse` in `check-package.js` stripped it silently, so the
  build passed. Both files are now BOM-free, and `check-package.js` checks the
  raw bytes of the packaged manifests (source files and the entries inside the
  VSIX) and fails the build if a BOM is present.
- **LSP diagnostics for unsaved editor buffers.** `textDocument/didOpen` and
  `didChange` used to report only lexer/parser diagnostics for a buffer that was
  not saved. The server now parses the buffer text in memory and loads its
  imports from disk (`ModuleLoader::loadFromText`), so type errors (MK3xxx) and
  missing modules (MK4002) are reported before saving. Only diagnostics that
  belong to the buffer's own path are published to that document.
- **Repository layout check** (`scripts/check_repo_layout.ps1`): fails on
  forbidden work files (`MKOD_TEST_REPORT.md`, `PATCH_NOTES.md`, `PROGRESS.md`,
  `VERIFY.md`), unexpected root entries and build artifacts; wired into CTest
  (`repo_layout`), `examples/build_all.ps1` and the installer/archive builds.
- **DLL dependency check** (`scripts/check_dependencies.ps1`): `markk.exe`,
  `mkod.exe`, `mkod_rt.dll` and generated executables must not import
  `vcruntime`/`msvcp`.
- **Native backend `*p` load bug**: 8/16/32-bit loads used the wrong ModRM
  mode and read pointer bits instead of the pointed-to value.

### Added

- **Language server (`markk lsp`)**:
  - `textDocument/definition` - go to the declaration of the identifier under
    the cursor (functions/structs/enums/consts first, then `let`/`var`).
  - `textDocument/references` - every identifier with the same spelling;
    `context.includeDeclaration` toggles the declaration.
  - `textDocument/rename` - workspace edit for every occurrence, plus
    `textDocument/prepareRename` (`{range, placeholder}` or `null`).
  - `textDocument/signatureHelp` - signatures of functions declared in the
    buffer and of built-in/std functions, with the active parameter index
    (trigger characters `(` and `,`).
  - `workspace/symbol` - top-level functions, structs, enums and globals of
    every open document, filtered by the query (case-insensitive substring).
  - Diagnostics for unsaved buffers include semantic checks (see Fixed).
  - `tests/integration/test_lsp.ps1` now exercises every request, the
    unsaved-buffer MK3006 diagnostic and its clearing after `didChange`.
- **Machine-readable diagnostics**: `markk --diagnostics-format colon` (alias
  `msvc`) prints one `file:line:col: error MK####: message` line per diagnostic;
  `--diagnostics-format text` (default) is unchanged. Accepted by `build`, `run`,
  `check`, `test`.
- **VS Code extension 1.0.2** (`mkod.mkod` 1.0.2, `mkod-1.0.2.vsix`):
  - `$mkod` problem matcher for `file:line:col: severity MK####: message` lines;
  - `mkod` task type and task provider (**MKOD: Build**, **MKOD: Run**,
    **MKOD: Check**, **MKOD: Test**) running
    `markk <command> --diagnostics-format colon <file>` with the problem matcher;
  - **Test Explorer** controller: discovers `.mkod` files under the workspace
    `tests` folder and runs `markk test <file> --cache-dir <temp> --report
    <temp>` so the workspace is not polluted;
  - snippets for `std.compress`, `std.zip`, `std.regex`, `std.thread` and
    `std.http` (imports and round trips).
  - `markk test <file>` now accepts a single `.mkod` file (one-program run,
    used by the Test Explorer); directory mode is unchanged.

- **Native backend PE resources and build options**:
  - every native executable gets a `VS_VERSIONINFO` resource (ProductName,
    CompanyName, FileDescription, FileVersion), a built-in manifest
    (`asInvoker`, UTF-8 active code page, DPI PerMonitorV2, long paths,
    Windows 10/11 `supportedOS`) and `DYNAMIC_BASE`, `NX_COMPAT`,
    `HIGH_ENTROPY_VA` with a correct PE checksum;
  - new options for `build` and `run`: `--subsystem console|windows`,
    `--icon <file.ico>`, `--manifest <file>`, `--product-name`, `--company`,
    `--description`, `--file-version <a.b.c.d>`.
- **Reproducible native builds**: the PE `TimeDateStamp` comes from
  `SOURCE_DATE_EPOCH` or is 0; two builds of the same input are bit-identical
  (`mkod_pe_resources` test).
- **Panic with source location**: after the unchanged first line
  `MKOD panic: <message>`, both backends print
  `  at <file.mkod>:<line>:<col> in fn <name>` to stderr
  (`mkod_panic_location` test).
- **Debug map (`-g`)**: the native backend writes `<name>.mkodmap` next to the
  executable (function boundaries, string table) and panic output includes a
  `call stack:` trace (`mkod_debug_map` test).
- **Incremental native cache**: the cache key combines the compiler version,
  build options, PE options, source hashes and the `mkod_rt.dll` hash; unchanged
  input prints `<name>.exe up to date`, `--force` rebuilds
  (`mkod_native_cache` test).
- **`std.compress`**: own DEFLATE (RFC 1951), zlib (RFC 1950) and gzip
  (RFC 1952) implementation: `deflate_raw`, `inflate_raw`, `zlib_compress`,
  `zlib_decompress`, `gzip_compress`, `gzip_decompress` and `*_default`
  wrappers. Decoders take an explicit `max_output` byte limit. Verified against
  reference zlib vectors (`tests/std/compress_test.mkod`).
- **`std.regex`**: the own non-recursive engine (MKOD 1.0.2) replaces
  `std::regex`: literals, classes and ranges, `\d \w \s` and negations, `\b`/`\B`,
  anchors, capturing and non-capturing groups, alternation, greedy and lazy
  quantifiers `* + ? {m,n}`, backreferences `\1..\9`. The matcher runs on an
  explicit stack with a configurable step limit (default 1 000 000), so a
  pathological pattern cannot overflow the stack or hang. New `Regex` type
  (`create`, `valid`, `error`, `error_pos`, `group_count`, `find_at`, `groups`,
  `matches`, `free`) and `set_step_limit`/`reset_step_limit`/`step_limit`.
  Existing functions (`valid`, `matches`, `contains`, `find`, `find_from`,
  `find_all`, `split`, `replace`, `replace_all`, `quote`) are unchanged.
  `tests/std/regex_test.mkod` (`mkod_e2e_regex`).
- **`std.websocket`**: WebSocket client (RFC 6455) for `ws://` and `wss://`
  (`connect`, `send_text`, `send_binary`, `recv`, `recv_text`, `recv_binary`,
  `recv_typed`, `ping`, `close`, `free`), built on WinHTTP's WebSocket API so
  `wss://` uses the operating system TLS stack. WinHTTP performs the upgrade
  handshake and validates `Sec-WebSocket-Accept`; framing, masking,
  fragmentation and close codes are handled by the runtime
  (`runtime/src/rt_websocket.cpp`). `tests/web/websocket_test.mkod`
  (`mkod_e2e_websocket`) runs an echo server in the same program and checks
  text, binary and close frames on both backends.
- **`std.zip`**: reads and writes stored (method 0) and DEFLATE (method 8)
  entries; `add_text_deflated`, `add_bytes_deflated`, `entry_method`,
  `set_limits`/`reset_limits` (zip-bomb limits: max entry size 64 MiB, max
  ratio 200:1). `extract_all` rejects absolute paths and `..` traversal.
  `tests/integration/test_zip_interop.ps1` checks archives produced by Windows
  `Compress-Archive`.
- **Scripts**: `scripts/parity.ps1` (native vs MSVC stdout/exit parity for every
  program under `tests/`, 27 programs / 54 checks), `scripts/check_dependencies.ps1`,
  `scripts/perf.ps1` (benchmarks, `tests/perf/`), `scripts/sign.ps1` (optional
  Authenticode signing when `MKOD_SIGN_CERT`/`MKOD_SIGN_PASSWORD` are set),
  `scripts/verify_clean_machine.ps1` and `scripts/sandbox/mkod-verify.wsb`.

### Changed

- Version 1.0.2 everywhere: `MarkK 1.0.2 (MKOD)`, `VERSION.txt`, CMake,
  `MKOD-1.0.2-Setup.exe`, `%LOCALAPPDATA%\mkod\1.0.2`, VS Code extension
  `mkod.mkod 1.0.2` (`mkod-1.0.2.vsix`), dispatcher `bin\mkod.exe` 1.0.2,
  README, AI reference, CHANGELOG.
- `PROMPT_FOR_AI_MODELS.MD`: version 1.0.2, native pipeline (AST -> IR -> x64 ->
  PE) next to the MSVC path, the 10.1 example uses `extern "user32.dll":`,
  `std.system`/`std.hash` marked as compatibility modules (new code uses
  `std.clipboard`/`std.dialog` and `std.crypto`), 13.1 updated for 1.0.2,
  `--diagnostics-format colon` documented.
- `README.md` rewritten for 1.0.2: native backend features, repository layout
  check and release scripts, LSP/VS Code features, Test Explorer, updated
  command line and diagnostics rendering.
- `markk test` prints a single-file run as suite `test`; `--report` is only
  written when requested (docs point at `.mkod-cache\test-report.md`).

### Performance

The native backend keeps the 1.0.1 string optimisations (origin tracking, literal
slot fixes, slab pool) and adds the incremental cache. Benchmarks from
`scripts/perf.ps1` (`tests/perf/`, 3 runs, median internal µs, Release x64):

| Benchmark | 1.0.0 (native) | 1.0.1 (native) | 1.0.2 (native) | 1.0.2 (msvc) |
| --- | ---: | ---: | ---: | ---: |
| hello start (wall) | n/a | ~3.20 ms | ~15.85 ms* | ~13.66 ms* |
| `print_line` ×100k → file (internal) | 1 824 950 µs | 24 964 µs | 6 854 µs | 6 147 µs |
| `"x = {i}"` ×100k | 1 321 µs | 1 343 µs | 10 553 µs | 1 996 µs |
| `"x = {f64}"` ×100k | 37 356 µs | 7 095 µs | 18 209 µs | 8 963 µs |
| `std.sb` 10k appends | n/a | 67 µs | 683 µs | 94 µs |
| str calls ×100k | 1 418 µs | 1 439 µs | 9 935 µs | 2 170 µs |
| compare + len ×100k | 307 µs | 347 µs | 1 237 µs | 405 µs |
| 1 MB split / join / replace | 1 921 / 1 615 / 1 933 µs | 1 226 / 1 143 / 2 179 µs | 2 333 / 1 347 / 966 µs | 1 628 / 1 277 / 2 169 µs |
| 1 MB find | <1 µs | 1 µs | 1 µs | 0 µs |
| array sum ×100k | n/a | n/a | 11 753 µs | 1 115 µs |
| loop ×15M | n/a | n/a | 22 878 µs | 6 003 µs |
| fib(30) | n/a | n/a | 7 512 µs | 4 433 µs |

\* The 1.0.2 numbers were measured on a busy machine (wall times vary by load);
the native backend is consistently faster than MSVC on string benchmarks and
slower on tight integer loops (1.5-5x). See `tests/perf/` and `scripts/perf.ps1`.

### Known limitations

- `std.websocket` is a client only: the server side (upgrading a request from
  `std.http.HttpServer`) is planned for a later release. `wss://` uses the
  operating system TLS stack through WinHTTP and was not exercised by the
  automated tests (only `ws://127.0.0.1` is covered).
- `std.regex` differences from the previous `std::regex` (ECMAScript) engine:
  no lookahead/lookbehind, no Unicode character classes or `\u`/`\p` escapes,
  and a pathological pattern that exceeds the step limit returns "no match"
  instead of taking exponential time. Patterns with `{m,n}` must be written
  `{{m,n}}` inside a MKOD string literal (the `{` is interpolation).
- Zip64 archives are not supported (`std.zip` documents this).
- `markk -g` on the native backend writes `.mkodmap` and frame markers; the
  call stack is a linear frame trace, not a symbolized stack.
- Interactive VS Code flows (Test Explorer UI, task UI, QuickPick) are covered
  by mocked activation tests and a VSIX build, not by `@vscode/test-electron`.
- The native backend does not parse arbitrary C headers (`extern "C": include`);
  use `extern "<dll>":` or `--backend=msvc`.

## Multi-version installs (2026-12-18)

MKOD is now installed as a set of side-by-side compiler versions behind a small
dispatcher. The compiler, the payload and the VS Code extension are all 1.0.1;
the extension version always follows the MKOD version.

### Added

- **Version dispatcher** (`dispatcher/`, `common/version.hpp`): `bin\mkod.exe`
  and `bin\markk.exe` scan the installation root (`%LOCALAPPDATA%\mkod` or
  `MKOD_HOME`), sort versions by semver and launch the selected
  `<root>\<version>\markk.exe` via `CreateProcessW` with correctly quoted
  arguments. Selection priority: `--use` (`--mkod-version`, `-U`),
  `MKOD_VERSION`, `.mkod-version` in the current/parent folder, the global
  default in `config.json`, then the newest installed version. Requests accept
  exact versions, prefixes (`1.0`), `latest` and `stable`; unknown versions
  report **MK6008** with the installed list and exit code 2.
- **Version management commands**: `mkod versions [--json]`,
  `mkod use <version> [--local]`, `mkod which`, `mkod uninstall-version`,
  `mkod --version`. The dispatcher exports `MKOD_STD`,
  `MKOD_RUNTIME_INCLUDE`, `MKOD_RUNTIME_LIB` and `MKOD_RUNTIME_DLL` for the
  selected folder, so older 1.0 payloads work unchanged.
- **Installer**: installs into `<root>\<version>`, copies the dispatcher to
  `<root>\bin`, adds only `bin` to the per-user `PATH`, migrates an old direct
  version folder on `PATH`, and supports `--root`, `--set-default`, `--list`,
  `--uninstall [version]` and `--uninstall-all`; without `--root` it uses
  `MKOD_HOME` and then `%LOCALAPPDATA%\mkod`, like the dispatcher. `config.json`
  stores the global default; removal of the last version cleans up `bin`,
  `config.json` and the `PATH` entry.
- **Projects pin their compiler**: `markk new` writes `.mkod-version`;
  `markk doctor` reports the active version and selection source.
- **VS Code extension 1.0.1** (same version as MKOD): status-bar version indicator, **MKOD: Select
  Version** (global via `mkod use`, workspace via `.mkod-version`), **MKOD:
  Show Versions**, **MKOD: Install Instructions**, `mkod.version` and
  `mkod.installRoot` settings, watchers on the install root and
  `.mkod-version`, and a missing-version warning with recovery actions.
  Build/Run/Check/New Project and the terminal use the selected version.
- **Extension version parity**: the VSIX is named and versioned like the MKOD
  release (`mkod-1.0.1.vsix`, `mkod.mkod` 1.0.1); an in-place update removes
  obsolete `mkod-*.vsix` packages from the version folder and selects the
  package for the current version.
- **Tests**: `tests/versioning/probe.cpp` (`mkod_probe.exe`), CLI tests
  `test_versioning.ps1` (55 checks), installer tests
  `test_installer_versions.ps1` (21 checks), real-install tests
  `test_real_versions.ps1` (7 checks, SKIP=77 when versions are missing) and
  VS Code Node tests `versioning.test.js` (13 checks); all wired into CTest
  as `mkod_versions*`.

### Fixed

- **VS Code extension failed to register commands (`command 'mkod.runFile'
  not found`).** A missing closing brace in `showMissingWarning()` made
  `extensions/vscode/extension.js` fail to parse, so `activate()` never ran and
  no command was registered. Commands are now registered first, wrapped by an
  error guard, and status-bar/watcher/version-scan failures are logged to the
  **MKOD** output channel without blocking command registration. **MKOD: Select
  Version** is exposed as an editor-title, Explorer-title and context-menu
  button, and the status bar remains clickable.
- **Same-version extension reinstall.** `MKOD-1.0.1-Setup.exe` removes old
  `mkod.mkod-*` unpacked extension folders before installing the current VSIX
  with `code --install-extension ... --force`.
- **Build and test guards.** `extensions/vscode/scripts/check-package.js`
  verifies command IDs, `main`, version 1.0.1, activation events and the actual
  VSIX contents; `activation.test.js` activates the extension with a mocked
  VS Code API (including simulated scan/UI failures). Both run during the VSIX
  build and in CTest.
- **`markk run` / `markk test` on Cyrillic and other non-ASCII paths
  (Windows 10).** `runProgramAttached()` and `runProgramWithTimeout()` treated
  narrow `argv` paths as UTF-8, so `CreateProcessW` could not find a program
  whose path contained characters such as Cyrillic; `markk run` then reported
  `error MK6007: cannot run '...'` even though the executable had been built
  correctly. The driver now builds the wide command line from
  `std::filesystem::path::wstring()`, converts program arguments from the
  active ANSI code page (`CP_ACP`), reports the real Win32 launch error,
  distinguishes a launch failure from a negative program exit code, and falls
  back to `CP_ACP` when displaying non-UTF-8 path strings. Regression test:
  `tests/integration/test_unicode_path.ps1` (`mkod_cli_unicode_path`).

### Changed

- Documentation (`README.md`, `PROMPT_FOR_AI_MODELS.MD`, `VERSION.txt`,
  `VERIFY.md`, `PATCH_NOTES.md`, `PROGRESS.md`) describes the installation
  root layout, dispatcher commands, selection priority and `.mkod-version`.

### Notes

- Interactive VS Code extension flows (status bar, QuickPick, watchers) are
  covered by unit tests on `versioning.js`, mocked activation tests and a VSIX
  build, but not by `@vscode/test-electron`; see `VERIFY.md` section 12.

## 1.0.1 (2026-12-18)

Patch release for MKOD 1.0. Backwards compatible: any valid MKOD 1.0 program
continues to compile and run with both the MSVC and native backends. Both
backends support the complete language and all 42 standard-library modules.

### Fixed

- Fixed: VS Code extension failed to register commands (command 'mkod.runFile' not found).
- **`str` performance / ~45 ms operations.**
  - `std.io` output is buffered (64 KiB for files/pipes, line-buffered for real
    consoles; ASCII fast path; cached console mode/code page; `WriteConsoleW`
    only for non-ASCII console text). `print_line` in a file/pipe dropped from
    ~18.25 µs/line to ~0.25 µs/line (100 000 lines: 1 824 950 µs → 24 964 µs).
  - Floating-point interpolation uses `std::to_chars` fixed(6) instead of
    `std::to_string(double)`/`snprintf`; 100 000 `"{f64}"` interpolations went
    from ~37.4 ms to ~7.1 ms while keeping six fractional digits.
  - Integer formatting uses a small stack formatter (`std::to_chars` helpers),
    no locale or temporary stream.
  - New `std.sb` (`StringBuilder`) gives amortised O(1) append: building 30 000
    bytes took ~67 µs vs ~10.9 ms for repeated `text = text + "abc"`.
- **`u8`/`u16`/`u32`/`u64` were emitted as signed types.** `makeIntType` in
  `compiler/sema/types.cpp` always created `TypeKind::Int`; unsigned types are
  now real `mkod::uN`, fixing unsigned arithmetic/formatting (`std.random` range
  modulo, `u32` Win32 results, `[u8]` arrays).
- **README / reference inconsistencies** documented in 1.0.1: `class` is a value
  type (same as `struct`), the string interpolation example interpolates fields
  (not a struct), ranges are inclusive (`..=` is MK2037), `let` field/element
  assignment quirk, `new`/`delete` wording, `std.process` section, module count.
- **MSVC programs no longer depend on vcruntime/msvcp.** `cl.exe` is invoked
  with `/MT`/`/MTd`; `mkod_rtlib.lib`, `markk.exe`, the installer and
  `mkod_rt.dll` are all built with the static CRT. `dumpbin /dependents hello.exe`
  lists only `KERNEL32.dll`.
- **Clearer MK6005** (no MSVC found) with actionable advice (`--backend=native`,
  Build Tools, `MKOD_VSDEVCMD`, `markk doctor`) and new **MK6007** for native
  unsupported constructs / no available backend.

### Added

- **Level 1 toolchain**
  - `--link=static` (default) and `--link=dll`; own `mkod_rt.dll` +
    `mkod_rt.lib` import library (both static CRT); generated programs copy
    `mkod_rt.dll` next to the executable for `--link=dll`.
  - `markk doctor` prints backends, VsDevCmd path, std/runtime include, static
    library, DLL, import library and readiness.
  - DLL dependency whitelist test (`tests/integration/check_dll_dependencies.ps1`)
    wired into CTest for both link modes.
- **Full native x64 backend** (`compiler/backend/native.cpp`, `--backend=auto|
  native|msvc`): own PE32+ writer with import table (no cl/link/clang/gcc/as).
  Supports the complete language: scalars and f64/f32, strings/arrays/
  `[T; N]`, structs/classes and methods, enums, `match`, function values and
  Windows x64 callbacks, pointers/`new`/`delete`, globals, checked `/` and `%`
  panics, `for-in` over ranges/arrays/strings, interpolation and all 42
  standard-library modules. Native executables import runtime helpers from the
  shipped `mkod_rt.dll` (heavy DLLs delay-loaded) and system DLLs only; no
  MSVC toolchain is required to build any standard MKOD program.
- **P2 standard-library modules** (12 modules, documented in
  `PROMPT_FOR_AI_MODELS.MD` section 14, tested in `tests/std/p2_*_test.mkod`,
  demonstrated by `examples/p2_*_demo.mkod`):
  - `std.term` — ANSI/VT styles, 24-bit/256 colours, cursor movement, screen
    clearing, console size and `enable_vt`.
  - `std.uuid` — UUID v4, time-ordered v7, nil/format/parse/validate/version/
    variant/timestamp.
  - `std.url` — percent encoding/decoding, query parsing/building (`Query`) and
    URL splitting (`Url`).
  - `std.csv` — RFC 4180 parser/writer for `[[str]]` rows, delimiters, quotes,
    embedded newlines, escaping helpers and cell access.
  - `std.crypto` — SHA-1/SHA-256/SHA-512, HMAC-SHA256/512, PBKDF2-HMAC-SHA256,
    constant-time compare, binary-safe variants and random helpers.
  - `std.encoding` — Base64, URL-safe Base64, hex, UTF-8↔UTF-16 and
    UTF-8↔Windows-1251 conversion.
  - `std.xml` — XML DOM parser (`XmlDoc`) with attributes, CDATA, comments and
    entities, plus `escape`/`unescape`/`element` builders.
  - `std.regex` — ECMAScript regular expressions: valid/match/contains/find/
    find_from/find_all/split/replace/replace_all/quote.
  - `std.zip` — stored-method ZIP writer/reader/extractor (`ZipWriter`, list/
    read/extract), readable by Explorer/7-Zip.
  - `std.dialog` — native message boxes, confirm, open/save file and folder
    pickers.
  - `std.clipboard` — clipboard text get/set/clear/append/availability.
  - `std.registry` — registry string/i64 read/write/delete, key/value checks,
    value/subkey enumeration and HKCU app helpers.
- **`markk fmt` / `markk format`** — source formatter (LF, 4-space indentation
  levels, trailing whitespace removal, final newline) with `--check`.
- **`markk lsp`** — JSON-RPC language server over stdin/stdout: initialize/
  shutdown, `publishDiagnostics` (full front-end when the buffer matches disk,
  lexer/parser diagnostics for unsaved buffers), completion, hover, document
  symbols and `textDocument/formatting`.
- **`markk run <file> [args...]`** now forwards extra arguments (including
  flags after `--`) to the built program; `std.args` sees them unchanged.
- **`extern "<dll>":`** DLL import form (no C headers), e.g.
  `extern "kernel32.dll": fn GetTickCount() -> u32`; works in MSVC and native.
- **New standard-library modules** (all documented in
  `PROMPT_FOR_AI_MODELS.MD` section 14, tested in `tests/std/`, with examples):
  - `std.sb` — `StringBuilder` (`create/append/append_char/append_i64/
    append_f64/len/clear/to_str/free` + `append_i32/append_bool/valid`).
  - `std.strings` — trim/pad/repeat/replace_all/split_lines/case, starts/ends/
    contains, `parse_i64/parse_f64/parse_bool` with bool success, `format_f64`,
    hex/bin/oct/dec formatting, `utf8_len`, `is_valid_utf8`,
    `utf8_code_points`.
  - `std.collections` — `StrMap`, `StrI64Map`, `I64Map`, `StrSet`, `I64Set`,
    `I64Stack`, `StrStack`, `I64Queue`, `StrQueue`, typed sort/reverse/binary
    search/unique and min/max/sum.
  - `std.random` — xorshift64* `Rng` and shared stream (`seed`, `next_i64`,
    `range`, `next_f64`), BCrypt secure bytes/hex/i64 and typed `shuffle_*`.
  - `std.datetime` — `DateTime`, local/UTC conversion, ISO 8601 parse/format,
    add days/hours/ms, weekday/day-of-year, diffs, leap year, days-in-month.
  - `std.test` — `assert*` (i32/i64/str/bool/f64 + tolerance), counters,
    `report`, `finish` (0/1), `skip` (77).
  - `std.process` — `run`/`shell`/`run_capture`/`capture`/`start`/`available`
    (CreateProcessW through `cmd.exe /C`).
- `tests/perf/` benchmarks (start, print, interpolation, f64, concatenation,
  StringBuilder, split/join/replace/find, str calls, comparison/len).
- `tests/native/` parity tests (`markk --backend=native` vs `--backend=msvc`),
  including `extern "dll":`.
- `CHANGELOG.md`, `PATCH_NOTES.md`, `VERIFY.md`, `PROGRESS.md`.

### Changed

- Version 1.0.1 everywhere: `MarkK 1.0.1 (MKOD)`, `VERSION.txt`, CMake,
  `MKOD-1.0.1-Setup.exe`, `%LOCALAPPDATA%\mkod\1.0.1`, VS Code extension
  `mkod.mkod 1.0.1` (`mkod-1.0.1.vsix`, repackaged with version selection),
  README, AI reference.
- Installer payload includes `mkod_rt.dll`, `runtime/lib/mkod_rt.lib`, new std
  modules and the 1.0.1 VSIX; `mkod.cmd`/`markk.cmd` stay relocatable.
- README Requirements: Visual Studio is only needed to build the compiler and
  for the optional MSVC backend; no VC++ Redistributable is required.
- `PROMPT_FOR_AI_MODELS.MD`: sections updated for 1.0.1 (backend, doctor, link
  modes, extern DLL form, new modules, diagnostics MK6007/MK6009, corrected
  wording, unified line endings, trailing blank lines removed).

### Performance (100 000 operations unless noted, Release x64, same machine)

| Benchmark | 1.0.0 | 1.0.1 | Notes |
| --- | ---: | ---: | --- |
| `print_line` ×100k → file (internal) | 1 824 950 µs | 24 964 µs | buffered output, 0.25 µs/line |
| `print_line` ×100k → file (wall) | ~1 843 ms | ~1 031 ms | includes disk/process |
| `"x = {i}"` ×100k | 1 321 µs | 1 343 µs | SSO path; unchanged |
| `"x = {f64}"` ×100k | 37 356 µs | 7 095 µs | `std::to_chars` fixed(6) |
| concatenation, 10k appends | 9 650 µs | 10 870 µs | use `std.sb` |
| `std.sb` 10k appends | n/a | 67 µs | amortised O(1) |
| 1 MB split / join / replace | 1 921 / 1 615 / 1 933 µs | 1 226 / 1 143 / 2 179 µs | linear |
| 1 MB find | <1 µs | 1 µs | first match |
| str calls ×100k | 1 418 µs | 1 439 µs | unchanged |
| compare + len ×100k | 307 µs | 347 µs | unchanged |
| hello start (MSVC) | ~4.61 ms | ~2.79 ms | /MT static CRT |
| hello start (native) | n/a | ~3.20 ms | delay-loaded runtime DLL |

(Benchmarks are in `tests/perf/`; timings vary by machine. `clock` uses
`QueryPerformanceCounter` via `std.time.ticks_us`.)

### Known limitations / notes

- The native backend does not parse arbitrary C headers or link arbitrary C
  import libraries through the legacy `extern "C": include ... link ...` form;
  use `extern "<dll>":` imports (no headers) or the optional MSVC backend for
  that case. All MKOD language features and all 42 standard-library modules
  work natively without Visual Studio.
- `std.zip` writes and reads **stored** (uncompressed, method 0) ZIP entries;
  compressed entries produced by other tools are listed but not decompressed.
- `std.dialog` pickers are interactive Windows dialogs (not exercised by
  automated tests; `available()` and constants are tested).
- `markk -g` / `--debug` affects the MSVC backend (`/Zi /Od`); the native
  backend emits release code.
- LSP diagnostics for unsaved editor buffers use the lexer/parser; save the
  file (or open an on-disk file) to get full semantic diagnostics.
- The formatter normalises line endings, indentation levels, trailing
  whitespace and the final newline; it does not re-wrap long expressions or
  reorder declarations.
