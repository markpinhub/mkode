# PATCH_NOTES - MKOD 1.0.1

Дата: 2026-12-18. Ветка: 1.0.

## Assumptions

1. **Native backend scope.** Полный уровень 2 реализован: native x64 backend
   компилирует весь язык MKOD (массивы, struct/class, enum, `match`, f64/f32,
   строки/интерполяцию, function values, `ptr`/`new`/`delete`, глобалы) и все
   42 модуля стандартной библиотеки напрямую в x64/PE32+ без cl/link/clang/
   gcc/as. Runtime-хелперы (строки, массивы, файлы, сеть, GUI, crypto и т.д.)
   берутся из поставляемой `mkod_rt.dll`; это честная зависимость от
   собственного runtime, а не от Visual C++.
2. **`--link`** относится к MSVC backend: `static` = `mkod_rtlib.lib` (/MT,
   один exe), `dll` = `mkod_rt.lib` + `mkod_rt.dll` рядом с exe. Native
   всегда импортирует `mkod_rt.dll` (тоже без VC runtime).
3. **`std.process`** выполняет команды через `cmd.exe /C <command>` — так
   работают shell-синтаксис, `echo`, `exit N`, pipe/redirection. `run_capture`
   перенаправляет stdout+stderr во временный файл (без deadlock на pipe).
4. **`std.datetime`**: `DateTime` хранит календарные поля; `utc=true` читает/
   пишет поля как UTC, `false` — как локальное время. `parse_iso` принимает
   `YYYY-MM-DDTHH:MM:SS[.fff][Z]` (и пробел вместо T), без смещений зон.
5. **`std.test`**: без перегрузок языка имена типизированы —
   `assert_eq_i64/i32/str/bool/f64`, `skip()` возвращает 77, `finish()` — 0/1.
6. **Кодировка документации.** `PROMPT_FOR_AI_MODELS.MD` и README остаются на
   английском; `PATCH_NOTES.md`, `PROGRESS.md`, `VERIFY.md` — на русском.
7. **P2-модули** реализованы полностью (12 модулей), а также `markk fmt`,
   `markk lsp` и проброс аргументов в `markk run`. Для `std.zip` поддержаны
   stored-записи (method 0) — этого достаточно для архивов, создаваемых самим
   MKOD и читаемых Explorer/7-Zip; deflate-распаковка чужих архивов вынесена
   в заметки (см. CHANGELOG «Known limitations / notes»).
8. **Форматтер и LSP.** `markk fmt` нормализует переводы строк, отступы
   (4 пробела на уровень), хвостовые пробелы и завершающий перевод строки.
   `markk lsp` — настоящий JSON-RPC сервер по stdin/stdout: diagnostics,
   completion, hover, documentSymbol и formatting; для несохранённого буфера
   диагностика лексическая/синтаксическая, для файла на диске — полный
   front-end (импорты + типы).
9. **Несколько версий.** Установочный корень (`%LOCALAPPDATA%\mkod` или
   `MKOD_HOME`) содержит папки версий (`1.0`, `1.0.1`, ...), `config.json` с
   глобальной версией по умолчанию и `bin\` с диспетчером `mkod.exe` /
   `markk.exe`. В `PATH` добавляется только `<root>\bin`; прямая папка версии,
   оставленная установщиком 1.0 в `PATH`, при установке заменяется на
   `<root>\bin`, чтобы старая версия продолжала работать без переустановки.
   `--dir` по-прежнему означает папку версии, а корень — её родитель.
   Без `--root` установщик, диспетчер и расширение используют `MKOD_HOME`,
   если он задан, иначе `%LOCALAPPDATA%\mkod`.
10. **Выбор версии.** Приоритет: `--use` (`--mkod-version`, `-U`), затем
   `MKOD_VERSION`, затем `.mkod-version` в текущей или ближайшей родительской
   папке, затем `default` из `config.json`, затем новейшая установленная
   версия по semver (стабильная предпочтительнее prerelease при равенстве
   базы). Запросы: точная версия, префикс (`1.0` = папка `1.0`, иначе
   новейшая `1.0.x`), `latest`, `stable`. Неизвестная версия — MK6008,
   список установленных версий и код возврата 2. `markk new` пишет
   `.mkod-version`; `markk doctor` показывает активную версию.
11. **Ограничения проверки версий.** На тестовой машине реально установлены
   только 1.0 и временно 1.0.1; VS Code-расширение проверено юнит-тестами
   `versioning.js` (Node из VS Code), мок-активацией (`activation.test.js`) и
   сборкой VSIX, но без `@vscode/test-electron`: интерактивные пути (status bar,
   QuickPick, watcher) в запущенном VS Code вручную не прогонялись. Это отмечено
   как `UNVERIFIED` в `VERIFY.md`.
12. **Проверка VSIX без `vsce`.** На машине нет установленного `vsce`, поэтому
   `extensions/vscode/scripts/check-package.js` читает центральный каталог
   готового VSIX (ZIP) сам и проверяет наличие `extension.vsixmanifest`,
   `extension/package.json`, main-файла, `versioning.js` и зависимостей. Это
   эквивалент `vsce ls` для hand-crafted VSIX; при использовании `vsce package`
   его `ls` можно добавить отдельно. Скрипт также сверяет id команд
   `contributes.commands` с `registerCommand` в `extension.js`, меню,
   activationEvents, `engines.vscode` и версию 1.0.1.

## Статус по пунктам задания

### A. Производительность `str` - выполнено

- Бенчмарки: `tests/perf/bench_start.mkod`, `bench_print.mkod`,
  `bench_interp.mkod`, `bench_interp_f64.mkod`, `bench_concat.mkod`,
  `bench_concat_sb.mkod`, `bench_string_ops.mkod`, `bench_str_calls.mkod`,
  `bench_cmp_len.mkod`.
- Найденные причины: (1) `mk_rt_print_*` на каждый вызов делал
  `GetStdHandle`+`GetConsoleMode`+`MultiByteToWideChar`+`WriteFile` и
  аллокацию `std::string`; (2) `mkod::toString(double)` использовал
  `std::to_string` → `snprintf("%f")` с локалью; (3) конкатенация в цикле
  O(n²) (решается `std.sb`).
- Исправления в `runtime/src/rt_core.cpp` и
  `runtime/include/mkod/runtime.hpp`: буферизованный `OutputWriter` (64 KiB
  файл/pipe, построчный для консоли, ASCII fast path, кэш mode/codepage),
  ручной формат целых, `std::to_chars` для f64 (fixed 6), `std.sb` backing.
- Добавлен `std.sb`: `StringBuilder.create/append/append_char/append_i64/
  append_f64/len/clear/to_str/free` (+ `append_i32/append_bool/valid`).
- Таблица «до/после» — в `CHANGELOG.md` и ниже.

### B. Toolchain без Visual Studio и VC++ runtime

#### Уровень 1 - выполнен полностью
- `/MT` для генерируемых exe (`compiler/backend/toolchain.cpp`), для
  `mkod_rtlib`, `mkod_rt.dll`, `markk.exe` и установщика
  (`CMAKE_MSVC_RUNTIME_LIBRARY`). `dumpbin /dependents hello.exe` =
  только `KERNEL32.dll`; `markk.exe` = только `KERNEL32.dll`;
  `mkod_rt.dll` = system DLLs (тяжёлые — delay-load).
- Собственная `mkod_rt.dll` + `mkod_rt.lib`; режимы `--link=static|dll`;
  `mkod run`/`build` копируют `mkod_rt.dll` рядом с exe для `dll`/native.
- Улучшен MK6005; добавлен MK6007; добавлен `markk doctor`.
- Тест белого списка DLL: `tests/integration/check_dll_dependencies.ps1`,
  CTest `mkod_dll_dependencies_static` и `..._dll` (проходят).
- Установщик: `MKOD-1.0.1-Setup.exe`, кладёт `mkod_rt.dll`,
  `runtime/lib/mkod_rt.lib`, новые std-модули.

#### Уровень 2 - выполнен полностью
- Реализован native backend: `compiler/backend/native.cpp/.hpp` (AST → x64
  machine code → PE32+ writer с import table, без cl/link/clang/gcc/as),
  `--backend=auto|native|msvc`, `extern "<dll>":`. Функции используют
  Windows x64 ABI (GPR/XMM, shadow space, стековые аргументы), поэтому
  function values работают как callbacks потоков/GUI/graphics.
- **Поддержано на native:** все типы (`i8..u64`, `bool`, `char`, `f32/f64`,
  `str`, `[T]`, `[T; N]`, struct/class, enum, `ptr`, `fn(...)`), литералы,
  интерполяция, конкатенация/сравнение строк, арифметика (включая float и
  checked `/`/`%` panic), бинарные/унарные операции, `if/elif/else`, `while`,
  C-style `for`, `for-in` по range/массиву/строке, `return`, `break`/
  `continue`, `match`, struct init, методы/статические методы, `new`/`delete`,
  `ptr`/разыменование/адрес, глобалы, рекурсия, вызовы всех функций
  (включая >4 аргументов), импорт `extern "C"` из `mkod_rt.dll` и
  `extern "<dll>":`. Компилируются все 42 std-модуля.
- **Проверено:** `markk test tests --suite all` — **36/36 PASS** (native по
  умолчанию); `ctest` — **34/34** (включая `mkod_native_matches_msvc_program`,
  e2e P2-тестов, LSP и 4 теста версий); старые тесты `native/basic`, `hello`,
  `extern_dll` сравниваются с MSVC выводом и кодом возврата.
- Ограничение: legacy `extern "C": include ... link ...` (парсинг C-заголовков
  и произвольные import-библиотеки) остаётся за MSVC backend; для native
  используйте `extern "<dll>":`.

### C. Стандартная библиотека

#### P1 - выполнено полностью
- `std/sb.mkod`, `std/strings.mkod`, `std/collections.mkod`,
  `std/random.mkod`, `std/datetime.mkod`, `std/test.mkod`,
  `std/process.mkod`.
- Тесты: `tests/std/sb_test.mkod`, `strings_test.mkod`,
  `collections_test.mkod`, `random_test.mkod`, `datetime_test.mkod`,
  `test_module_test.mkod`, `process_test.mkod` (все проходят).
- Примеры: `examples/sb_demo.mkod`, `strings_demo.mkod`,
  `collections_demo.mkod`, `random_demo.mkod`, `datetime_demo.mkod`,
  `test_demo.mkod`, `process_demo.mkod`.
- Разделы 14.24–14.30 в `PROMPT_FOR_AI_MODELS.MD`, строки в README.

#### P2 - выполнено полностью
- Реализованы 12 модулей: `std.term`, `std.uuid`, `std.url`, `std.csv`,
  `std.crypto`, `std.encoding`, `std.xml`, `std.regex`, `std.zip`,
  `std.dialog`, `std.clipboard`, `std.registry` + runtime-хелперы в
  `runtime/src/rt_p2.cpp` (BCrypt crypto, XML DOM, std::regex, ZIP stored,
  Win32 dialogs/clipboard/registry, UTF-16/CP1251, console VT/size).
- Тесты: `tests/std/p2_text_test.mkod`, `p2_crypto_test.mkod`,
  `p2_system_test.mkod` (все PASS на native и в CTest e2e).
- Примеры: `examples/p2_text_demo.mkod`, `examples/p2_tools_demo.mkod`.
- Все модули и API описаны в `PROMPT_FOR_AI_MODELS.MD` (разделы 14.31–14.42).

### D. Документация, версия, исправления - выполнено
- README: `class` = value type; рабочий пример интерполяции
  `"point = ({origin.x}, {origin.y})"`; число модулей 42, добавлены P1/P2
  модули, native backend = полный язык/std, `fmt`/`lsp`, `run` args; Requirements
  без обязательной VS; 1.0.1 везде; doctor/backend/link/extern DLL.
- Справочник: заголовок 1.0.1, 42 модуля, разделы 14.24–14.42 (P1 + P2),
  10.1 `extern "<dll>":`, 3 команды/опции, MK6007/MK6009, 5.2 `1.0.x`,
  7.4 диапазоны, 17.1 п.13, `std.sb`, native/doctor, версия 1.0.1, удалены
  хвостовые пустые строки и CRLF.
- `CHANGELOG.md` создан с таблицей производительности и полным списком 1.0.1.
- Версия: `markk --version` → `MarkK 1.0.1 (MKOD)`, VERSION.txt (root и
  dist), CMake 1.0.1, установщик `MKOD-1.0.1-Setup.exe` /
  `%LOCALAPPDATA%\mkod\1.0.1`, VSIX `mkod-1.0.1.vsix` / `mkod.mkod 1.0.1`,
  README, справочник.

### E. Инструменты 1.0.1 - выполнено
- `markk fmt` / `markk format`: форматтер в `compiler/driver/format.cpp/.hpp`
  (LF, 4 пробела на уровень, без хвостовых пробелов, финальный newline),
  `--check`; CTest `mkod_cli_fmt_check`.
- `markk lsp`: JSON-RPC сервер в `compiler/driver/lsp.cpp/.hpp`
  (`initialize`, `shutdown`, `exit`, `textDocument/didOpen/didChange/didSave/
  didClose`, `publishDiagnostics`, `completion`, `hover`, `documentSymbol`,
  `formatting`); CTest `mkod_cli_lsp_initialize` (PowerShell-клиент).
- `markk run <file> [args...]`: аргументы программы пробрасываются в
  `CreateProcessW`, включая флаги после `--`; `std.args` их видит.

### F. Несколько версий и переключение версий - выполнено

- **Диспетчер** `dispatcher/main.cpp` (+ общий `common/version.hpp`):
  сканирует корень, сортирует версии по semver, выбирает по приоритету
  `--use`/`MKOD_VERSION`/`.mkod-version`/`config.json`/latest, поддерживает
  `versions [--json]`, `use <version> [--local]`, `which`, `uninstall-version`,
  `--version`. Запуск дочернего `markk.exe` — через `CreateProcessW` с явным
  квотированием аргументов (пути с пробелами и UTF-16 передаются корректно;
  `_wspawnv` их ломал). Для старых версий 1.0 диспетчер выставляет
  `MKOD_STD`, `MKOD_RUNTIME_INCLUDE`, `MKOD_RUNTIME_LIB`, `MKOD_RUNTIME_DLL`.
  Неизвестная/отсутствующая версия — MK6008 + список версий + код 2.
- **Установщик** `installer/main.cpp`: ставит payload в `<root>\<version>`,
  кладёт диспетчер в `<root>\bin`, добавляет в `PATH` только `bin`, переносит
  старую прямую запись `...\mkod\1.0` на `bin`, пишет `config.json`
  (`--set-default`), умеет `--list`, `--uninstall [version]`,
  `--uninstall-all`; при удалении версии чистит `PATH`, если удалён последний
  вариант. `build_installer.ps1` встраивает VSIX `mkod-1.0.1.vsix`.
- **`markk new`** пишет `.mkod-version` с версией создавшего компилятора;
  **`markk doctor`** показывает активную версию и источник выбора.
- **VS Code extension 1.0.1** (версия всегда совпадает с версией MKOD): `versioning.js` (чистая логика выбора,
  semver-сравнение, чтение `config.json`/`.mkod-version`), status bar,
  команды `mkod.selectVersion`, `mkod.showVersions`,
  `mkod.installInstructions`, настройки `mkod.version`, `mkod.installRoot`,
  watcher'ы на корень установки и `.mkod-version`, предупреждение о
  missing version; Build/Run/Check/New Project и терминал работают через
  `mkod --use <version>` или `markk.exe` выбранной версии.
- **Версия расширения = версия MKOD**: VSIX называется `mkod-1.0.1.vsix`
  (`mkod.mkod` 1.0.1); при обновлении установщик удаляет устаревшие
  `mkod-*.vsix` из `<version>\extensions\vscode` и выбирает пакет текущей
  версии, поэтому старое расширение 1.0.2 не устанавливается.
- **Исправление `command 'mkod.runFile' not found`**: в `extension.js` не было
  закрывающей `}` у `showMissingWarning()`, из-за чего файл не парсился и
  `activate()` не регистрировал команды. Команды теперь регистрируются первыми,
  обёрнуты в error guard, ошибки сканирования/UI пишутся в OutputChannel `MKOD`
  и не мешают активации. `MKOD: Select Version` добавлена кнопкой в
  editor/title, view/title (Explorer) и editor/context.
- **Защита сборки и тесты**: `check-package.js` проверяет package/код/VSIX,
  `activation.test.js` активирует расширение с моком VS Code API (включая
  исключение сканирования и ошибки UI), оба запускаются в
  `build_extensions.ps1` и CTest (`mkod_extension_*`). Установщик перед
  `--install-extension ... --force` удаляет старые папки `mkod.mkod-*`;
  `test_installer_extension_cleanup.ps1` — 7/7.
- **Тесты**: `tests/versioning/probe.cpp` (`mkod_probe.exe` — тест-двойник
  `markk.exe`), `test_versioning.ps1` (55 проверок), `test_installer_versions.ps1`
  (21), `test_real_versions.ps1` (7, SKIP=77 без реальных 1.0/1.0.1),
  `run_vscode_tests.ps1` + `extensions/vscode/test/versioning.test.js`
  (13 проверок на Node из VS Code), `activation.test.js` (4), `check-package.js`;
  всё подключено к CTest как `mkod_versions*` и `mkod_extension*`.
  `ctest -R mkod_versions` — 4/4 (real может быть SKIP), полный CTest — 40/40.

### G. Windows 10: пути с кириллицей и MK6007 - выполнено

- **Причина MK6007 на Windows 10 с русской локалью.** `markk run` собирал
  `hello.exe` (native и MSVC), но затем `runProgramAttached()`/`runProgramWithTimeout()`
  конвертировали путь из `argv` через `MultiByteToWideChar(CP_UTF8, ...)`,
  хотя `main(int, char**)` на Windows отдаёт argv в активной ANSI-кодировке
  (`CP_ACP`, для русского Windows — CP1251). Для пути вида
  `C:\Users\Администратор\...\Привет\hello.exe` `CreateProcessW` получал
  неверный UTF-16 и не запускал файл; драйвер печатал
  `error MK6007: cannot run '...'`. Воспроизведено локально с каталогом
  `tests_scratch_mk6007\Привет` (до исправления — MK6007, после — `Hello, MKOD!`).
- **Исправление** `compiler/backend/toolchain.cpp/.hpp`: широкая командная
  строка строится из `fs::path::wstring()`, аргументы программы переводятся из
  `CP_ACP`, Win32-ошибка запуска показывается через `FormatMessage`; `RunResult`
  отделяет ошибку запуска от отрицательного кода возврата программы (например,
  NTSTATUS). `runProgramWithTimeout()` получил те же поля
  `launchFailed`/`win32Error`/`launchError`.
- **Вывод путей** `compiler/driver/main.cpp`: `writeUtf8ToHandle()` сначала
  проверяет строгий UTF-8, а при ошибке декодирует как `CP_ACP`; кириллические
  пути в `built ...` и ошибках больше не превращаются в `?????`.
- **Регрессия:** `tests/integration/test_unicode_path.ps1` создаёт каталог
  `Привет мир` (имя собирается из кодовых точек, сам скрипт ASCII), копирует
  туда `hello.mkod`, проверяет `markk run` (native), прямой запуск exe и
  `markk test`; CTest `mkod_cli_unicode_path` — passed. Вручную также проверены
  native и MSVC на `tests_scratch_mk6007\Привет`.
- **Проверка установленного layout:** `MKOD-1.0.1-Setup.exe --yes --no-path
  --no-extensions --root ...\Установка MKOD`, затем с `MKOD_HOME=<root>`
  `bin\mkod.exe run examples\hello.mkod -o ...\Привет мир\hello.exe` —
  собрано и запущено, `Hello, MKOD!`, exit 0; `mkod_rt.dll` рядом с exe.
  Автотест: `tests/versioning/test_installer_unicode_path.ps1` (CTest
  `mkod_installer_unicode_path`), полный CTest — 40/40.


## Производительность: до и после

Замеры на одной машине (Windows x64, Release, `std.time.ticks_us`, если не
указано иное; 100 000 операций):

| Бенчмарк | До (1.0.0) | После (1.0.1) | Комментарий |
| --- | ---: | ---: | --- |
| `print_line` ×100k в файл (внутреннее время) | 1 824 950 µs | 24 964 µs | 0.25 µs/строка, буфер 64 KiB |
| `print_line` ×100k в файл (wall) | ~1 843 ms | ~1 031 ms | включает диск/процесс |
| `"x = {i}"` ×100k | 1 321 µs | 1 343 µs | SSO, без регрессии |
| `"x = {f64}"` ×100k | 37 356 µs | 7 095 µs | `std::to_chars` fixed(6) |
| конкатенация, 10k | 9 650 µs | 10 870 µs | O(n²), использовать `std.sb` |
| `std.sb`, 10k | n/a | 67 µs | амортизированный O(1) |
| 1 MB split / join / replace | 1 921 / 1 615 / 1 933 µs | 1 226 / 1 143 / 2 179 µs | линейно |
| 1 MB find | <1 µs | 1 µs | первое вхождение |
| передача/возврат str ×100k | 1 418 µs | 1 439 µs | без изменений |
| сравнение + len ×100k | 307 µs | 347 µs | без изменений |
| старт hello (MSVC) | ~4.61 ms | ~2.79 ms | /MT |
| старт hello (native) | n/a | ~3.20 ms | delay-load системы DLL |

Ориентиры задания: интерполяция <1 µs (факт: 0.013 µs для i64 и 0.071 µs
для f64), print_line в файл/pipe <2 µs (факт: 0.25 µs), старт <5 ms (факт:
2.79 ms MSVC / 3.20 ms native), split/replace линейны (подтверждено).
Конкатенация `text = text + ...` остаётся O(n²) по семантике языка; штатный
способ — `std.sb`.

## Проверки, выполненные запуском

- `cmake --build build` (MSVC 14.52, VS 18 Community) — успешно.
- `ctest --test-dir build --output-on-failure` — **40/40** (юнит, CLI, fmt,
  LSP, e2e, DLL whitelist, native parity включая `program.mkod`, P2 e2e,
  `mkod_cli_unicode_path`, `mkod_installer_unicode_path`,
  `mkod_versions_{dispatch,extension,installer,real}`,
  `mkod_extension_{package_check,activation,vsix_check,installer_cleanup}`).
- `markk test tests --suite all --report MKOD_TEST_REPORT.md` — **36/36 PASS**
  (включая `tests/std/p2_*`, `tests/native/*`, `tests/perf/*`).
- `powershell -File examples\build_all.ps1 -Clean -Run` — **19/19** примеров
  собираются и завершаются с кодом 0.
- `dumpbin /dependents`: `hello.exe` (static) = KERNEL32.dll; `markk.exe` =
  KERNEL32.dll; `mkod_rt.dll` = system DLLs (тяжёлые delay-load);
  `hello_dll.exe` = mkod_rt.dll + KERNEL32.dll.
- Clean install `MKOD-1.0.1-Setup.exe --yes --no-path --no-extensions --root <temp>`
  (включая `MKOD_HOME`-root), `bin\mkod.exe versions`, сборка/запуск
  `examples\hello.mkod`, `--uninstall-all` — корень удалён; см. `VERIFY.md`.
- `mkod --version` → `MKOD 1.0.1 (dispatcher)` + `Compiler: 1.0.1 (...)`;
  `mkod doctor` — все пути ready; `mkod new` пишет `.mkod-version`.
- Версионные тесты: `test_versioning.ps1` 55/55, `test_installer_versions.ps1`
  21/21, `test_real_versions.ps1` 7/7 (реальные 1.0 + 1.0.1),
  `versioning.test.js` 13/13, `activation.test.js` 4/4,
  `test_installer_extension_cleanup.ps1` 7/7; `check-package.js` — OK для
  исходников и готового VSIX.
- VSIX установлен в изолированный профиль VS Code:
  `code --extensions-dir <temp> --user-data-dir <temp> --install-extension
  dist\...\mkod-1.0.1.vsix --force` → `mkod.mkod@1.0.1`.
- Артефакты (SHA-256): `dist\MKOD-1.0.1-Setup.exe`
  `19765F0BC84C33D1611C44D659C697DED94925D05B0D68AAA29AE2B9B69B271E`;
  `mkod-1.0.1.vsix`
  `43E383D77E75B2FACEA616986A4B83627CCA8EB89C6CED5DB1A66A646DDEB26C`.
  Хэш `MKOD_1.0.1_Release.zip` — в `dist\SHA256SUMS.txt` (архив собирается
  последним).

## Изменённые и созданные файлы (основное)

Созданы: `std/sb.mkod`, `std/strings.mkod`, `std/collections.mkod`,
`std/random.mkod`, `std/datetime.mkod`, `std/test.mkod`, `std/process.mkod`,
`std/term.mkod`, `std/uuid.mkod`, `std/url.mkod`, `std/csv.mkod`,
`std/crypto.mkod`, `std/encoding.mkod`, `std/xml.mkod`, `std/regex.mkod`,
`std/zip.mkod`, `std/dialog.mkod`, `std/clipboard.mkod`, `std/registry.mkod`,
`runtime/src/rt_process.cpp`, `runtime/src/rt_native.cpp`, `runtime/src/rt_p2.cpp`,
`compiler/backend/native.hpp`, `compiler/backend/native.cpp`,
`compiler/driver/format.hpp/.cpp`, `compiler/driver/lsp.hpp/.cpp`,
`common/version.hpp`, `dispatcher/main.cpp`, `dispatcher/CMakeLists.txt`,
`extensions/vscode/versioning.js`, `extensions/vscode/test/versioning.test.js`,
`extensions/vscode/test/activation.test.js`,
`extensions/vscode/scripts/check-package.js`,
`tests/versioning/probe.cpp`, `tests/versioning/test_versioning.ps1`,
`tests/versioning/test_installer_versions.ps1`,
`tests/versioning/test_installer_extension_cleanup.ps1`,
`tests/versioning/test_real_versions.ps1`,
`tests/versioning/run_vscode_tests.ps1`,
`tests/perf/*.mkod`, `tests/std/*.mkod` (включая `p2_*`),
`tests/native/*.mkod`, `tests/integration/check_dll_dependencies.ps1`,
`tests/integration/native_compare.ps1`, `tests/integration/test_lsp.ps1`,
`tests/integration/test_unicode_path.ps1`,
`tests/versioning/test_installer_unicode_path.ps1`,
`examples/*_demo.mkod` (9 новых),
`CHANGELOG.md`, `PATCH_NOTES.md`, `VERIFY.md`, `PROGRESS.md`, `VERSION.txt`.

Изменены: `runtime/src/rt_core.cpp`, `runtime/src/rt_time.cpp`,
`runtime/include/mkod/runtime.hpp`, `runtime/include/mkod/rt_platform.hpp`,
`runtime/CMakeLists.txt`, `compiler/sema/types.cpp`,
`compiler/backend/toolchain.cpp`, `compiler/backend/toolchain.hpp`, `compiler/backend/native.cpp`,
`compiler/driver/main.cpp`, `compiler/parser/parser.cpp`,
`compiler/ast/ast.hpp`, `compiler/codegen/codegen.cpp`,
`compiler/CMakeLists.txt`, `CMakeLists.txt`, `installer/main.cpp`,
`installer/build_installer.ps1`, `installer/build_source_zip.ps1`,
`extensions/build_extensions.ps1`, `extensions/vscode/package.json`,
`extensions/vscode/extension.js`, `extensions/vscode/versioning.js`,
`extensions/vscode/extension.vsixmanifest`, `extensions/vscode/README.md`,
`extensions/vscode/media/step-new-project.md`,
`extensions/vscode/media/step-build-run.md`,
`README.md`, `PROMPT_FOR_AI_MODELS.MD`, `tests/CMakeLists.txt`.

## Roadmap 1.0.2 (дополнительные улучшения)

1. Native: разбор C-заголовков / произвольных import-библиотек для legacy
   `extern "C": include ... link ...`; debug-информация для `-g`.
2. `std.zip`: deflate-сжатие/распаковка (сейчас stored method 0).
3. LSP: семантическая диагностика несохранённых буферов (через временный файл
   или in-memory front-end), go-to-definition/references.
4. Форматтер: параметры стиля, перенос длинных выражений.
5. Дальнейшая оптимизация native-кода (регистровое распределение, инлайн).
