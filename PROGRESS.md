# PROGRESS - MKOD 1.0.1 patch

Чек-лист задания. Отметка `[x]` ставится только после фактической проверки.

## 0. Подготовка
- [x] Прочитаны `PROMPT_FOR_AI_MODELS.MD` и `README.md`
- [x] Созданы `PROGRESS.md`, `PATCH_NOTES.md`, `VERIFY.md`, `CHANGELOG.md`
- [x] Сняты базовые замеры производительности (`tests/perf/`)

## A. Производительность `str`
- [x] Бенчмарки: старт, print в консоль/файл, интерполяция, конкатенация, split/join/replace/find, передача str, f64, сравнение/len
- [x] Найдена причина ~45 мс (print без буферизации; f64 `snprintf`/локаль; O(n²) конкатенация)
- [x] Исправление (буферизация вывода, `std::to_chars`, ручной формат целых)
- [x] `std.sb` (StringBuilder)
- [x] Таблица «до/после» в `PATCH_NOTES.md` и `CHANGELOG.md`

## B. Toolchain без Visual Studio / VC++ runtime
- [x] Уровень 1: `/MT` для runtime, компилятора, установщика и генерируемых exe
- [x] Уровень 1: собственная `mkod_rt.dll` + `mkod_rt.lib`, режимы `--link=static|dll`
- [x] Уровень 1: тест белого списка DLL для собранного hello.exe (static/dll)
- [x] Уровень 1: понятная ошибка MK6005 (+ MK6007)
- [x] `markk doctor`
- [x] Уровень 2: native backend — полный язык и все 42 std-модуля (arrays, struct/class, enum, match, f64, интерполяция, function values, ptr/new/delete, глобалы, callbacks Win64 ABI); проверено 36/36 native-тестами
- [x] `markk fmt` / `markk format` (форматтер, `--check`) и `markk lsp` (JSON-RPC: diagnostics/completion/hover/symbols/formatting)
- [x] `markk run <file> [args...]` пробрасывает аргументы программы (включая флаги после `--`)
- [x] Установщик и README (Requirements)

## C. Стандартная библиотека
### P1
- [x] `std.sb`
- [x] `std.strings`
- [x] `std.collections`
- [x] `std.random`
- [x] `std.datetime`
- [x] `std.test`
- [x] `std.process` (добавлен для устранения расхождения README/справочника)
### P2
- [x] `std.term` (ANSI/VT, цвета, курсор, размер, `enable_vt`)
- [x] `std.uuid` (v4, v7, parse/format/valid/version/variant/timestamp)
- [x] `std.url` (encode/decode, Query, parse_query/build_query, Url)
- [x] `std.csv` (RFC 4180 parse/format, delimiter, quotes, escaping, cell)
- [x] `std.crypto` (SHA-1/256/512, HMAC-SHA256/512, PBKDF2, constant-time)
- [x] `std.encoding` (Base64/Base64URL/hex, UTF-8↔UTF-16, CP1251)
- [x] `std.xml` (DOM parser XmlDoc, attributes, CDATA, entities, escape/element)
- [x] `std.regex` (valid/matches/contains/find/find_all/split/replace/quote)
- [x] `std.zip` (stored ZIP writer/reader/extractor, ZipWriter)
- [x] `std.dialog` (message/confirm/info/warning/error, open/save/folder)
- [x] `std.clipboard` (available/get/set/clear/append/has_text)
- [x] `std.registry` (read/write string/i64, delete, exists, list, HKCU helpers)
- [x] Runtime-хелперы P2 в `runtime/src/rt_p2.cpp`; тесты `tests/std/p2_text_test.mkod`, `p2_crypto_test.mkod`, `p2_system_test.mkod`; примеры `examples/p2_text_demo.mkod`, `p2_tools_demo.mkod`

## D. Документация и версия 1.0.1
- [x] README: `class` value type, рабочий пример интерполяции
- [x] Число модулей (42), P1 + P2 модули, `std.process`, форматтер/LSP, `run` args
- [x] 17.1 п.13, диапазоны, `let` поля
- [x] Новые модули, native backend (полный), `doctor`, `--link`, новый extern, `std.sb`, `fmt`/`lsp`
- [x] Единые переводы строк, без хвостовых пустых строк (prompt/README/docs)
- [x] Версия 1.0.1 везде (`markk --version`, VERSION.txt, CMake, установщик, VS Code, README, справочник)
- [x] `CHANGELOG.md`
- [x] Установщик `MKOD-1.0.1-Setup.exe`, source zip, SHA256SUMS

## E. Несколько версий и выбор версии
- [x] Общий разбор версий `common/version.hpp` (semver, сравнение, поиск, `config.json`)
- [x] Диспетчер `dispatcher/main.cpp`: `--use`/`MKOD_VERSION`/`.mkod-version`/`config.json`/latest, `versions [--json]`, `use [--local]`, `which`, `uninstall-version`, `--version`
- [x] `CreateProcessW` + квотирование аргументов (пробелы/UTF-16), env `MKOD_STD`/`MKOD_RUNTIME_*` для 1.0
- [x] MK6008 + список установленных версий + код 2
- [x] Установщик: `<root>\<version>`, `bin\mkod.exe`/`markk.exe`, PATH только на `bin`, миграция старой прямой записи, `config.json`, `--list`, `--set-default`, `--uninstall [v]`, `--uninstall-all`
- [x] `markk new` пишет `.mkod-version`; `markk doctor` показывает активную версию
- [x] VS Code extension 1.0.1: `versioning.js`, status bar, `mkod.selectVersion`, `mkod.showVersions`, `mkod.installInstructions`, watcher'ы, missing version
- [x] Тесты: `mkod_probe`, `test_versioning.ps1` (55/55), `test_installer_versions.ps1` (21/21), `test_real_versions.ps1` (7/7), `versioning.test.js` (13/13), CTest `mkod_versions*`
- [x] VSIX `mkod-1.0.1.vsix` и установщик с ним пересобраны
- [ ] UNVERIFIED: интерактивные сценарии extension в запущенном VS Code (нет `@vscode/test-electron`)

## F. Extension activation fix
- [x] Найдена причина `command 'mkod.runFile' not found`: отсутствовала `}` у `showMissingWarning()` в `extension.js`, файл не парсился и `activate()` не запускался
- [x] `extension.js`: команды регистрируются первыми, обработчики обёрнуты в error guard, ошибки пишутся в OutputChannel `MKOD`
- [x] `activate()`: status bar, watcher'ы и сканирование версий в try/catch; при отсутствии компилятора — сообщение с **How to install**
- [x] Команды `mkod.selectVersion` добавлены в editor/title, view/title (Explorer), editor/context; status bar и Command Palette сохранены
- [x] `extensions/vscode/scripts/check-package.js`: версия 1.0.1, `main`, id команд package↔код, меню, activationEvents, engines, зависимости, содержимое VSIX
- [x] `extensions/vscode/test/activation.test.js`: мок VS Code API, все команды зарегистрированы и вызываются; исключение сканирования и ошибки UI не ломают регистрацию
- [x] Проверки подключены к `extensions/build_extensions.ps1` (сборка VSIX падает при ошибке) и CTest (`mkod_extension_*`)
- [x] Установщик удаляет старые папки `mkod.mkod-*` и ставит VSIX с `--force`; тест `test_installer_extension_cleanup.ps1` 7/7
- [x] README/VERIFY: переустановка той же версии (`--uninstall-extension`, перезапуск, `--install-extension --force`)
- [x] CHANGELOG: строка Fixed в разделе 1.0.1
- [ ] UNVERIFIED: интерактивный запуск в GUI VS Code (`@vscode/test-electron` нет); проверены мок-активация, VSIX-check и установка пакета

## G. Windows 10: кириллические пути / MK6007
- [x] Воспроизведено на `tests_scratch_mk6007\Привет`: `markk run` (native и MSVC) печатал `error MK6007: cannot run '...?????...\hello.exe'`
- [x] Причина: `runProgramAttached()` / `runProgramWithTimeout()` конвертировали ANSI-путь из `argv` как UTF-8; `CreateProcessW` не находил exe
- [x] Исправлено: широкая командная строка из `fs::path::wstring()`, аргументы из `CP_ACP`, `RunResult` отделяет ошибку запуска от отрицательного exit code, Win32-ошибка через `FormatMessage`
- [x] `writeUtf8ToHandle()`: строгий UTF-8 с fallback на `CP_ACP` (пути больше не `?????`)
- [x] `tests/integration/test_unicode_path.ps1` + CTest `mkod_cli_unicode_path`; проверены `markk run` native/msvc, прямой запуск exe и `markk test`
- [x] Установленный layout: CTest `mkod_installer_unicode_path` (`test_installer_unicode_path.ps1`) — setup в `...\Установка MKOD`, `MKOD_HOME=<root>`, `bin\mkod.exe run ... -o ...\Привет мир\hello.exe` → `Hello, MKOD!`, exit 0; CTest 40/40
- [x] `PATCH_NOTES.md`, `VERIFY.md`, `CHANGELOG.md` обновлены

## Финальная проверка
- [x] Старые тесты и примеры проходят (`markk test tests --suite all`, 36/36; `examples/build_all.ps1 -Clean -Run` 19/19; CTest 40/40)
- [x] Версии: диспетчер, установщик, extension и реальные 1.0/1.0.1 проверены (55/55, 21/21, 13/13, 4/4 activation, 7/7 cleanup, 7/7 real; `ctest -R mkod_versions` 4/4)
- [x] Артефакты: `MKOD-1.0.1-Setup.exe`, `MKOD_1.0.1_Release.zip`, `mkod-1.0.1.vsix` пересобраны; SHA-256 в `dist\SHA256SUMS.txt`
- [x] hello.exe без vcruntime/msvcp (`dumpbin /dependents`: KERNEL32.dll; DLL: system DLLs)
- [x] Native parity: `native_compare.ps1` на hello/basic/extern_dll/program (полный язык: struct/enum/array/match)
- [x] Новые модули P1 и P2 покрыты тестами и примерами
- [x] `fmt`, `lsp`, `run` args проверены CTest/скриптами
- [x] `PATCH_NOTES.md`, `VERIFY.md`, `CHANGELOG.md` заполнены
- [ ] UNVERIFIED: запуск на чистой Windows VM без Visual Studio (см. VERIFY.md раздел 9)
