# MKOD for Windsurf

Windsurf is a VS Code family editor: it installs the same MKOD extension
package as Visual Studio Code (`extensions\vscode\mkod-<version>.vsix`), there
are no drop-in files for it. `markk editors install --editors windsurf` (and
the installer) removes stale `mkod.mkod-*` folders from
`%USERPROFILE%\.windsurf\extensions` and runs:

```
windsurf.cmd --install-extension <payload>\extensions\vscode\mkod-<version>.vsix --force
```

`markk editors remove --editors windsurf` runs
`windsurf.cmd --uninstall-extension mkod.mkod`. The launcher is looked up in
`%LOCALAPPDATA%\Programs\Windsurf\bin\windsurf.cmd`,
`%LOCALAPPDATA%\Programs\Windsurf\resources\app\bin\windsurf.cmd`,
`%ProgramFiles%\Windsurf\bin\windsurf.cmd` and finally on `PATH`.
