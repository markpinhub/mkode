// MkodCommands.cs - the MKOD: Build / Build and Run / Run commands (F5, Ctrl+F5).
//
// The commands build the current .mkod file (the active document, else
// main.mkod of the solution folder) with the MKOD dispatcher, print the
// compiler output in the MKOD output pane, list the diagnostics in the Error
// List and, for Build and Run / Run, start the executable that `markk build`
// produced. The dispatcher picks the compiler version exactly as it does on
// the command line (.mkod-version upwards from the project folder,
// MKOD_VERSION, config.json, latest).
using System;
using System.Collections.Generic;
using System.ComponentModel.Design;
using System.Diagnostics;
using System.IO;
using System.Threading.Tasks;
using Microsoft.VisualStudio.Shell;
using Microsoft.VisualStudio.Shell.Interop;
using Task = System.Threading.Tasks.Task;

namespace MKOD.VisualStudio
{
    internal static class MkodCommands
    {
        // Must match guidMkodCmdSet and the cmdid* symbols in MKODPackage.vsct.
        public static readonly Guid CommandSet = new Guid("7a4c1d52-9e3b-4f60-8a17-2c5d9e4b6a83");
        private const int CmdIdBuild = 0x0100;
        private const int CmdIdBuildAndRun = 0x0101;
        private const int CmdIdRun = 0x0102;
        private static readonly Guid OutputPaneGuid = new Guid("c2a4f6d8-7b3e-4a15-9d62-8e1f3c5a7b94");

        private static AsyncPackage _package;
        private static MkodErrorList _errorList;
        private static IVsOutputWindowPane _outputPane;

        public static async Task InitializeAsync(AsyncPackage package)
        {
            await package.JoinableTaskFactory.SwitchToMainThreadAsync();
            _package = package;
            _errorList = new MkodErrorList(package);
            var commandService = await package.GetServiceAsync(typeof(IMenuCommandService))
                as OleMenuCommandService;
            if (commandService == null) return;
            commandService.AddCommand(new MenuCommand(OnBuild, new CommandID(CommandSet, CmdIdBuild)));
            commandService.AddCommand(new MenuCommand(OnBuildAndRun,
                new CommandID(CommandSet, CmdIdBuildAndRun)));
            commandService.AddCommand(new MenuCommand(OnRun, new CommandID(CommandSet, CmdIdRun)));
        }

        private static void OnBuild(object sender, EventArgs e)
        {
            ThreadHelper.ThrowIfNotOnUIThread();
            Start(build: true, run: false);
        }

        private static void OnBuildAndRun(object sender, EventArgs e)
        {
            ThreadHelper.ThrowIfNotOnUIThread();
            Start(build: true, run: true);
        }

        private static void OnRun(object sender, EventArgs e)
        {
            ThreadHelper.ThrowIfNotOnUIThread();
            Start(build: true, run: true);
        }

        private static void Start(bool build, bool run)
        {
            ThreadHelper.ThrowIfNotOnUIThread();
            string target = ResolveTarget();
            if (target == null)
            {
                ShowMessage("MKOD: open a .mkod file or a solution with a main.mkod file first.");
                return;
            }
            string markk = MkodToolchain.FindMarkk();
            if (markk == null)
            {
                ShowMessage("MKOD was not found. Install MKOD or set MKOD_HOME to the MKOD folder " +
                            "(the dispatcher is <root>\\bin\\markk.exe).");
                return;
            }
            WriteOutput("MKOD: " + target + Environment.NewLine);
            // The build itself runs off the UI thread; FileAndForget observes the
            // joinable task so an unexpected exception is reported to the IDE
            // instead of being dropped.
            _package.JoinableTaskFactory.RunAsync(async () =>
            {
                MkodBuildResult result = await Task.Run(() => MkodToolchain.Build(markk, target));
                await _package.JoinableTaskFactory.SwitchToMainThreadAsync();
                ReportBuild(target, result);
                if (run && result.Succeeded) StartProgram(target);
            }).FileAndForget("MKOD/Build");
        }

        private static void ReportBuild(string target, MkodBuildResult result)
        {
            ThreadHelper.ThrowIfNotOnUIThread();
            if (!string.IsNullOrEmpty(result.Error))
            {
                WriteOutput("error: " + result.Error + Environment.NewLine);
            }
            if (!string.IsNullOrEmpty(result.Output))
            {
                WriteOutput(result.Output);
                if (!result.Output.EndsWith(Environment.NewLine, StringComparison.Ordinal))
                {
                    WriteOutput(Environment.NewLine);
                }
            }
            if (result.Succeeded)
            {
                WriteOutput("MKOD: build succeeded -> " + MkodToolchain.OutputExecutable(target) +
                            Environment.NewLine);
            }
            else if (!string.IsNullOrEmpty(result.Error))
            {
                WriteOutput("MKOD: build failed" + Environment.NewLine);
            }
            _errorList.Publish(result.Diagnostics, target);
        }

        private static void StartProgram(string target)
        {
            ThreadHelper.ThrowIfNotOnUIThread();
            string exe = MkodToolchain.OutputExecutable(target);
            if (!File.Exists(exe))
            {
                ShowMessage("MKOD: the program was not built: " + exe);
                return;
            }
            try
            {
                Process.Start(new ProcessStartInfo
                {
                    FileName = exe,
                    WorkingDirectory = Path.GetDirectoryName(exe),
                    UseShellExecute = true,
                });
                WriteOutput("MKOD: running " + exe + Environment.NewLine);
            }
            catch (Exception ex)
            {
                WriteOutput("error: cannot start " + exe + ": " + ex.Message + Environment.NewLine);
            }
        }

        // The active .mkod document, else main.mkod of the solution folder, else
        // the first .mkod file next to the solution.
        private static string ResolveTarget()
        {
            ThreadHelper.ThrowIfNotOnUIThread();
            try
            {
                var dte = Package.GetGlobalService(typeof(EnvDTE.DTE)) as EnvDTE.DTE;
                string active = dte?.ActiveDocument?.FullName;
                if (!string.IsNullOrEmpty(active) &&
                    active.EndsWith(MkodContentType.FileExtension, StringComparison.OrdinalIgnoreCase) &&
                    File.Exists(active))
                {
                    return active;
                }
            }
            catch (Exception)
            {
                // Without DTE the solution folder is still checked below.
            }
            string folder = SolutionDirectory();
            if (!string.IsNullOrEmpty(folder) && Directory.Exists(folder))
            {
                string main = Path.Combine(folder, "main.mkod");
                if (File.Exists(main)) return main;
                string[] candidates = Directory.GetFiles(folder, "*.mkod", SearchOption.TopDirectoryOnly);
                if (candidates.Length > 0)
                {
                    Array.Sort(candidates, StringComparer.OrdinalIgnoreCase);
                    return candidates[0];
                }
            }
            return null;
        }

        private static string SolutionDirectory()
        {
            ThreadHelper.ThrowIfNotOnUIThread();
            try
            {
                var solution = Package.GetGlobalService(typeof(SVsSolution)) as IVsSolution;
                if (solution == null) return null;
                string directory;
                string solutionFile;
                string userOptions;
                if (solution.GetSolutionInfo(out directory, out solutionFile, out userOptions) == 0 &&
                    !string.IsNullOrEmpty(directory))
                {
                    return directory;
                }
            }
            catch (Exception)
            {
            }
            return null;
        }

        private static IVsOutputWindowPane OutputPane()
        {
            ThreadHelper.ThrowIfNotOnUIThread();
            if (_outputPane != null) return _outputPane;
            var window = Package.GetGlobalService(typeof(SVsOutputWindow)) as IVsOutputWindow;
            if (window == null) return null;
            Guid guid = OutputPaneGuid;
            window.CreatePane(ref guid, "MKOD", 1, 1);
            IVsOutputWindowPane pane;
            window.GetPane(ref guid, out pane);
            _outputPane = pane;
            return _outputPane;
        }

        private static void WriteOutput(string text)
        {
            ThreadHelper.ThrowIfNotOnUIThread();
            IVsOutputWindowPane pane = OutputPane();
            if (pane == null) return;
            pane.OutputStringThreadSafe(text);
            pane.Activate();
        }

        private static void ShowMessage(string text)
        {
            ThreadHelper.ThrowIfNotOnUIThread();
            WriteOutput(text + Environment.NewLine);
            VsShellUtilities.ShowMessageBox(_package, text, "MKOD",
                OLEMSGICON.OLEMSGICON_WARNING, OLEMSGBUTTON.OLEMSGBUTTON_OK,
                OLEMSGDEFBUTTON.OLEMSGDEFBUTTON_FIRST);
        }
    }
}

