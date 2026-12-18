# VERIFY - MKOD 1.0.1

Точные команды для проверки патча. Выполнялись в `c:\MARKPIN\mkod` (Windows
10/11 x64, PowerShell; MSVC 14.52 / VS 18 Community установлен). Пометки:
`[x]` — проверено запуском в этом окружении; `[ ] UNVERIFIED` — требует
чистой машины/условия, которое здесь недоступно.

## 1. Сборка компилятора и runtime

```bat
call "C:\Program Files\Microsoft Visual Studio\18\Community\Common7\Tools\VsDevCmd.bat" -arch=x64
cmake -G Ninja -B build -S .
cmake --build build
```

Ожидается: `build\bin\markk.exe`, `build\bin\mkod_rt.dll`,
`build\lib\mkod_rtlib.lib`, `build\lib\mkod_rt.lib`, `build\bin\mkod_tests.exe`.
`[x]` выполнено.

## 2. Версия, doctor, справка

```powershell
.\build\bin\markk.exe --version
.\build\bin\markk.exe doctor
.\build\bin\markk.exe --help
```

Ожидается:
- первая строка `MarkK 1.0.1 (MKOD)`;
- doctor показывает `backend msvc: available`, `backend native: available
  (full language and standard library)`, пути std/runtime, `link=static: ready`,
  `link=dll: ready`, `result: ready`;
- help содержит `doctor`, `--backend`, `--link`, `fmt`, `lsp`.
`[x]` выполнено (см. финальный прогон).

## 3. CTest (юнит, CLI, e2e, DLL whitelist, native parity)

```bat
call "C:\Program Files\Microsoft Visual Studio\18\Community\Common7\Tools\VsDevCmd.bat" -arch=x64
ctest --test-dir build --output-on-failure --timeout 300
```

Ожидается: `100% tests passed, 0 tests failed out of 40`. Тесты включают:
- `mkod_dll_dependencies_static` — `hello.exe` зависит только от разрешённых
  системных DLL (фактически `KERNEL32.dll`);
- `mkod_dll_dependencies_dll` — `hello.exe` зависит от `mkod_rt.dll` +
  `KERNEL32.dll`, `mkod_rt.dll` — только системные DLL;
- `mkod_cli_fmt_check` — `markk fmt --check` на отформатированном файле;
- `mkod_cli_lsp_initialize` — реальный JSON-RPC initialize/shutdown/exit
  (`tests/integration/test_lsp.ps1`);
- `mkod_native_matches_msvc_hello/basic/extern_dll/program` — одинаковый вывод
  и код возврата native vs msvc (включая struct/enum/array/match);
- `mkod_e2e_p2_text/p2_crypto/p2_system` — P2-модули собираются и проходят;
- `mkod_cli_unicode_path` — `markk run` и `markk test` работают из каталога
  `Привет мир` (кириллица + пробел), exe запускается, `mkod_rt.dll` копируется;
- `mkod_installer_unicode_path` — установка setup в кириллический корень
  `Установка MKOD`, затем `bin\mkod.exe run` с `MKOD_HOME`.
`[x]` выполнено.

## 4. Полный прогон MKOD-тестов

```bat
build\bin\markk.exe test tests --suite all --timeout 120000 --report MKOD_TEST_REPORT.md
```

Ожидается: `36 passed, 0 failed, 0 skipped` — все `tests/std/*` (включая
`p2_text_test`, `p2_crypto_test`, `p2_system_test`), `tests/native/*`,
`tests/perf/*` проходят на native backend. `[x]` выполнено.

## 5. Белый список DLL вручную

```bat
call "C:\Program Files\Microsoft Visual Studio\18\Community\Common7\Tools\VsDevCmd.bat" -arch=x64
build\bin\markk.exe build examples\hello.mkod -o tests_scratch\hello.exe --backend=msvc --link=static --force
dumpbin /dependents tests_scratch\hello.exe
dumpbin /dependents build\bin\markk.exe
dumpbin /dependents build\bin\mkod_rt.dll
```

Ожидается: `hello.exe` и `markk.exe` — только `KERNEL32.dll`; в
`mkod_rt.dll` нет `VCRUNTIME140*.dll`/`MSVCP140*.dll` (только системные DLL;
тяжёлые — в delay-load). `[x]` выполнено.

## 6. Native backend

```bat
build\bin\markk.exe build examples\hello.mkod -o tests_scratch\hello_native.exe --backend=native --force
tests_scratch\hello_native.exe
build\bin\markk.exe build tests\native\basic.mkod -o tests_scratch\basic.exe --backend=native --force
tests_scratch\basic.exe
build\bin\markk.exe build tests\integration\program.mkod -o tests_scratch\native_program.exe --backend=native --force
tests_scratch\native_program.exe
build\bin\markk.exe build tests\std\p2_text_test.mkod -o tests_scratch\p2_text.exe --backend=native --force
tests_scratch\p2_text.exe
```

Ожидается:
- `hello_native.exe` печатает `Hello, MKOD!`, exit 0, рядом лежит
  `mkod_rt.dll`;
- `basic.exe` печатает `native-basic-bad` и `54` (так же, как MSVC-версия:
  `while total > 54` уменьшает 55 до 54);
- `native_program.exe` (struct/enum/array/match/интерполяция) работает и
  совпадает с MSVC (`mkod_native_matches_msvc_program`);
- `p2_text.exe` печатает `p2_text_ok=true`, exit 0.
`[x]` выполнено. Полный native-набор: `markk test tests --suite all` (36/36).

## 7. Бенчмарки

```bat
build\bin\markk.exe build tests\perf\bench_interp_f64.mkod -o tests_scratch\bench_interp_f64.exe --force
tests_scratch\bench_interp_f64.exe
build\bin\markk.exe build tests\perf\bench_concat_sb.mkod -o tests_scratch\bench_concat_sb.exe --force
tests_scratch\bench_concat_sb.exe
```

Ожидается: `interp_f64_us` в единицах тысяч (не 37 000+), `concat_sb_us`
десятки микросекунд. Значения этого прогона: см. `CHANGELOG.md`.
`[x]` выполнено.

## 8. Установщик и чистая установка

Сборка дистрибутива:

```powershell
powershell -ExecutionPolicy Bypass -File installer\build_source_zip.ps1
powershell -ExecutionPolicy Bypass -File installer\build_installer.ps1 -Clean
```

Ожидается (после синхронизации `dist\mkod-1.0.1`):
- `dist\MKOD_1.0.1_Release.zip` (один корень `MKOD-1.0.1\`);
- `dist\MKOD-1.0.1-Setup.exe` (payload содержит `mkod_rt.dll`,
  `runtime\lib\mkod_rt.lib`, 42 std-модуля, `mkod-1.0.1.vsix` и диспетчер
  `bin\mkod.exe` + `bin\markk.exe`).
`[x]` выполнено (см. отчёт; хэши в `dist\SHA256SUMS.txt`).

Чистая установка/удаление во временный корень:

```powershell
$root = Join-Path $env:TEMP 'mkod-101-verify'
if (Test-Path -LiteralPath $root) { Remove-Item -LiteralPath $root -Recurse -Force }
.\dist\MKOD-1.0.1-Setup.exe --yes --no-path --no-extensions --root $root
& "$root\bin\mkod.exe" --version
& "$root\bin\mkod.exe" doctor
& "$root\bin\mkod.exe" versions
Get-ChildItem "$root\1.0.1" -Name
.\dist\MKOD-1.0.1-Setup.exe --root $root --list
.\dist\MKOD-1.0.1-Setup.exe --root $root --uninstall-all --yes --no-extensions
Test-Path $root   # должно быть False
```

Ожидается: `MarkK 1.0.1 (MKOD)`; в `1.0.1` есть `mkod_rt.dll`,
`runtime\lib\mkod_rt.lib`, `std\sb.mkod`, `std\process.mkod`,
`std\term.mkod`, `std\regex.mkod`; `bin\mkod.exe` и `bin\markk.exe`
существуют, а `1.0.1\bin` — нет; `versions` показывает `1.0.1` со звёздочкой;
после `--uninstall-all` корень отсутствует, если в нём нет пользовательских
файлов (файлы, собранные в корне, setup не трогает). `[x]` выполнено
(чистая установка/удаление: `exists_after=False`; установка + сборка +
удаление: payload удалён, `.cache`/hello.exe остаются). Отдельно проверено:
без `--root` установщик берёт корень из `MKOD_HOME` (как диспетчер и
расширение), `--yes --no-path --no-extensions` + `--uninstall-all` удаляет
корень полностью.

## 9. Проверка без Visual Studio на чистой Windows

Сценарий: чистая Windows 10/11 x64 без Visual Studio/Build Tools и без
VC++ Redistributable; установить `MKOD-1.0.1-Setup.exe`; выполнить:

```bat
mkod build examples\hello.mkod -o hello.exe
hello.exe
```

Ожидается: сборка идёт native backend, `hello.exe` запускается и печатает
`Hello, MKOD!`. Полный native-набор (включая struct/enum/array/match/std и
P2-модули) проверен на машине разработчика: 36/36 тестов и 40/40 CTest
проходят без вызова MSVC при `--backend=native`; `dumpbin` показывает только
`KERNEL32.dll` + `mkod_rt.dll`, а `mkod_rt.dll` зависит только от системных DLL.
Однако **физически на чистой VM без Visual Studio не проверялось** —
`[ ] UNVERIFIED` (нужна чистая VM). Аналогично `[ ] UNVERIFIED`: запуск
`--backend=msvc` на машине без MSVC (должен быть MK6005 с подсказкой;
проверено только чтение кода/сообщений).

## 10. Обратная совместимость

```bat
build\bin\markk.exe check examples\hello.mkod
build\bin\markk.exe run examples\hello.mkod
build\bin\markk.exe check tests\applications\console\lang_features.mkod
build\bin\markk.exe run tests\applications\console\lang_features.mkod
```

Ожидается: старые примеры и тесты компилируются и работают; вывод
`lang_features` совпадает с комментарием в файле. `[x]` выполнено
(`markk test tests --suite all`, CTest e2e).

## 11. `markk run` args, `fmt`, `lsp`

```powershell
# run args
build\bin\markk.exe run examples\p2_text_demo.mkod
# (для std.args можно собрать тестовый файл и запустить: markk run file.mkod -- --flag value)

# fmt
build\bin\markk.exe fmt --check tests\fixtures\formatted.mkod   # exit 0
build\bin\markk.exe fmt --check examples\hello.mkod            # exit 1 (CRLF -> LF)

# lsp
powershell -NoProfile -ExecutionPolicy Bypass -File tests\integration\test_lsp.ps1 -Markk build\bin\markk.exe
```

Ожидается: `lsp OK: initialize + shutdown`, `fmt --check` возвращает 0 для
отформатированного файла и 1 для файла, требующего форматирования;
`markk run file.mkod -- --flag value` передаёт `--flag value` в `std.args`.
`[x]` выполнено (CTest `mkod_cli_fmt_check`, `mkod_cli_lsp_initialize`).

## 12. Несколько версий, диспетчер и VS Code extension

```powershell
# 1. Юнит/CLI-тесты диспетчера (временный корень с фейковыми версиями)
powershell -NoProfile -ExecutionPolicy Bypass -File tests\versioning\test_versioning.ps1 -Mkod build\bin\mkod.exe
# 2. Установщик: две версии рядом, PATH, --list, --uninstall, --uninstall-all
powershell -NoProfile -ExecutionPolicy Bypass -File tests\versioning\test_installer_versions.ps1 `
  -Setup dist\MKOD-1.0.1-Setup.exe -Shim build\bin\mkod.exe -Probe build\bin\mkod_probe.exe
# 3. Реальные 1.0 + 1.0.1 (SKIP=77, если их нет в %LOCALAPPDATA%\mkod)
powershell -NoProfile -ExecutionPolicy Bypass -File tests\versioning\test_real_versions.ps1
# 4. Логика extension, package/VSIX check и активация (мок VS Code API)
powershell -NoProfile -ExecutionPolicy Bypass -File tests\versioning\run_vscode_tests.ps1 `
  -Test extensions\vscode\test\versioning.test.js
powershell -NoProfile -ExecutionPolicy Bypass -File tests\versioning\run_vscode_tests.ps1 `
  -Test extensions\vscode\scripts\check-package.js `
  -Vsix dist\mkod-1.0.1\extensions\vscode\mkod-1.0.1.vsix
powershell -NoProfile -ExecutionPolicy Bypass -File tests\versioning\run_vscode_tests.ps1 `
  -Test extensions\vscode\test\activation.test.js
# 5. Установщик: удаление старой папки mkod.mkod-* и --force для VSIX
powershell -NoProfile -ExecutionPolicy Bypass -File tests\versioning\test_installer_extension_cleanup.ps1 `
  -Setup dist\MKOD-1.0.1-Setup.exe
```

Ожидается:
- `versioning tests: 55/55 checks passed`;
- `installer tests: 21/21 checks passed`;
- `real version tests: 7/7 checks passed` (или `SKIP` при отсутствии версий);
- `versioning.test.js: 13 checks`, `check-package OK: version 1.0.1,
  commands 7 declared / 7 registered, VSIX checked`, `activation tests OK:
  4 checks`, `extension cleanup tests: 7/7 checks passed`;
- `ctest -R mkod_versions` — 4/4 (тест `mkod_versions_real` может быть SKIP);
- полный `ctest` — 40/40.
`[x]` выполнено на машине разработки; `test_real_versions.ps1` прогонялся с
реально установленными `1.0` и `1.0.1`. Корень `%LOCALAPPDATA%\mkod` оставлен
с версиями `1.0` и обновлённым `1.0.1` (default `1.0.1`, `bin\`, `config.json`),
чтобы `mkod_versions_real` не переходил в SKIP.

Сборка VSIX и установщика:

```powershell
powershell -ExecutionPolicy Bypass -File extensions\build_extensions.ps1
powershell -ExecutionPolicy Bypass -File installer\build_installer.ps1 -Clean
Get-FileHash dist\MKOD-1.0.1-Setup.exe -Algorithm SHA256
Get-FileHash dist\mkod-1.0.1\extensions\vscode\mkod-1.0.1.vsix -Algorithm SHA256
```

`[x]` VSIX `mkod-1.0.1.vsix` собран; установщик пересобран с ним.
`[x]` Обновление поверх установки со старым `mkod-1.0.2.vsix`: установщик
удалил устаревший пакет, оставил `mkod-1.0.1.vsix` и выбирает пакет текущей
версии.
`[x]` Исправлена причина `command 'mkod.runFile' not found`: в
`extension.js` отсутствовала закрывающая `}` у `showMissingWarning()`, файл не
парсился и `activate()` не выполнялся. Теперь команды регистрируются первыми,
ошибки сканирования/UI пишутся в OutputChannel `MKOD`; `check-package.js` и
`activation.test.js` проходят при сборке VSIX и в CTest.
`[x]` Повторная установка той же версии:

```powershell
code --uninstall-extension mkod.mkod
# полностью закрыть все окна VS Code и открыть VS Code заново
code --install-extension "$PWD\dist\mkod-1.0.1\extensions\vscode\mkod-1.0.1.vsix" --force
code --list-extensions --show-versions | Select-String 'mkod.mkod'
```

Установщик перед `--install-extension ... --force` удаляет старые папки
`mkod.mkod-*`; это проверено `test_installer_extension_cleanup.ps1` (7/7) с
поддельным `code.cmd`, реальный профиль VS Code не затрагивается.

`[ ] UNVERIFIED`: интерактивные сценарии extension в запущенном VS Code
(status bar, QuickPick `MKOD: Select Version`, кнопка в editor/Explorer title,
watcher на `.mkod-version`, предупреждение о missing version) — автоматического
`@vscode/test-electron` теста нет; проверены `versioning.js`, мок-активация
(4 проверки), `check-package` и содержимое VSIX. Также `[ ] UNVERIFIED`: миграция
PATH с настоящей установки 1.0 (проверено на фейковой legacy-записи
`...\mkod\1.0` в `test_installer_versions.ps1`).

## 13. Windows 10: кириллические (не-ASCII) пути и MK6007

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tests\integration\test_unicode_path.ps1 `
  -Markk build\bin\markk.exe -Source examples\hello.mkod `
  -WorkDir build\unicode-path -Std std
```

Или вручную (каталог с кириллицей и пробелом):

```powershell
$dir = Join-Path $PWD 'tests_scratch\Привет мир'
New-Item -ItemType Directory -Force -Path $dir | Out-Null
& build\bin\markk.exe run examples\hello.mkod -o (Join-Path $dir 'hello.exe') `
  --backend=native --force
& build\bin\markk.exe run examples\hello.mkod -o (Join-Path $dir 'hello_msvc.exe') `
  --backend=msvc --link=static --force
```

Ожидается: `unicode-path OK: markk run and markk test work from a Cyrillic path`;
`markk run` печатает `built ...\Привет мир\hello.exe` и `Hello, MKOD!`,
код возврата 0; `mkod_rt.dll` лежит рядом с exe; `markk test` печатает
`1 passed, 0 failed`. CTest: `mkod_cli_unicode_path` и
`mkod_installer_unicode_path` — passed, всего 40/40.
`[x]` выполнено: до исправления оба запуска (`native` и `msvc`) падали с
`error MK6007: cannot run 'tests_scratch_mk6007\?????\hello.exe'`; после —
код 0 и `Hello, MKOD!`. Причина: путь из `argv` (CP1251) ошибочно
декодировался как UTF-8 перед `CreateProcessW`.

Проверка установленного layout с кириллическим корнем:

```powershell
$root = Join-Path $PWD 'tests_scratch\Установка MKOD'
.\dist\MKOD-1.0.1-Setup.exe --yes --no-path --no-extensions --root $root
$env:MKOD_HOME = $root
& (Join-Path $root 'bin\mkod.exe') run examples\hello.mkod `
  -o (Join-Path $root 'Привет мир\hello.exe') --backend=native --force
```

Ожидается: `built ...\Установка MKOD\Привет мир\hello.exe` и `Hello, MKOD!`,
exit 0. `[x]` выполнено (новый setup; `mkod.exe` берёт версию из `MKOD_HOME`,
`markk.exe` из `<root>\1.0.1`); после проверки `--uninstall-all`.
