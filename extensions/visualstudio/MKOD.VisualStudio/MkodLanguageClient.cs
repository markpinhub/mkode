// MkodLanguageClient.cs - the MKOD language server (markk lsp) in Visual Studio.
//
// Visual Studio's language server client starts `markk lsp` through the MKOD
// dispatcher for every .mkod file: <root>\bin\markk.exe applies the normal
// version selection (.mkod-version upwards from the project folder, MKOD_VERSION,
// config.json, latest) and runs the matching compiler. Diagnostics published by
// the server appear in the Error List with navigation to the line, and hover,
// completion, signature help, go to definition, references, rename, document
// symbols and formatting come from the same server.
using System;
using System.Collections.Generic;
using System.ComponentModel.Composition;
using System.Diagnostics;
using System.IO;
using System.Text;
using System.Threading;
using System.Threading.Tasks;
using Microsoft.VisualStudio.LanguageServer.Client;
using Microsoft.VisualStudio.Shell;
using Microsoft.VisualStudio.Shell.Interop;
using Microsoft.VisualStudio.Threading;
using Microsoft.VisualStudio.Utilities;

namespace MKOD.VisualStudio
{
    [ContentType(MkodContentType.Name)]
    [Export(typeof(ILanguageClient))]
    public sealed class MkodLanguageClient : ILanguageClient
    {
        private Process _process;
        private string _failure = "";

        public string Name => "MKOD Language Server";

        public IEnumerable<string> ConfigurationSections => null;

        public object InitializationOptions => null;

        // The dispatcher restarts when the project's .mkod-version changes.
        public IEnumerable<string> FilesToWatch => new[] { ".mkod-version" };

        public bool ShowNotificationOnInitializeFailed => true;

        public event AsyncEventHandler<EventArgs> StartAsync;

        public event AsyncEventHandler<EventArgs> StopAsync
        {
            add { }
            remove { }
        }

        public async Task OnLoadedAsync()
        {
            AsyncEventHandler<EventArgs> handler = StartAsync;
            if (handler != null) await handler.InvokeAsync(this, EventArgs.Empty);
        }

        public Task OnServerInitializedAsync()
        {
            return Task.CompletedTask;
        }


        public async Task<Connection> ActivateAsync(CancellationToken token)
        {
            string markk = MkodToolchain.FindMarkk();
            if (markk == null)
            {
                _failure = "MKOD was not found. Install MKOD (MKOD-1.0.6-Setup.exe) or set MKOD_HOME " +
                           "to the MKOD folder (the dispatcher is <root>\\bin\\markk.exe).";
                return null;
            }
            string folder = await ResolveWorkingDirectoryAsync(token).ConfigureAwait(false);
            // The language server is started on a thread-pool thread, never on
            // the main thread.
            await TaskScheduler.Default;
            var info = new ProcessStartInfo
            {
                FileName = markk,
                Arguments = "lsp",
                WorkingDirectory = folder,
                UseShellExecute = false,
                CreateNoWindow = true,
                RedirectStandardInput = true,
                RedirectStandardOutput = true,
                RedirectStandardError = true,
                StandardOutputEncoding = Encoding.UTF8,
                StandardErrorEncoding = Encoding.UTF8,
            };
            var process = new Process { StartInfo = info };
            process.ErrorDataReceived += (sender, e) => { };
            try
            {
                if (!process.Start())
                {
                    _failure = "The MKOD language server could not be started: " + markk;
                    return null;
                }
            }
            catch (Exception ex)
            {
                _failure = "The MKOD language server could not be started: " + ex.Message;
                return null;
            }
            process.BeginErrorReadLine();
            _process = process;
            return new Connection(process.StandardInput.BaseStream, process.StandardOutput.BaseStream);
        }

        public Task<InitializationFailureContext> OnServerInitializeFailedAsync(
            ILanguageClientInitializationInfo initializationState)
        {
            string message = _failure;
            if (string.IsNullOrEmpty(message))
            {
                message = "The MKOD language server did not start";
                if (initializationState != null && !string.IsNullOrEmpty(initializationState.StatusMessage))
                {
                    message += ": " + initializationState.StatusMessage;
                }
                message += ".";
            }
            return Task.FromResult(new InitializationFailureContext { FailureMessage = message });
        }


        public Task StopServerAsync()
        {
            Process process = _process;
            _process = null;
            if (process != null)
            {
                try
                {
                    if (!process.HasExited) process.Kill();
                }
                catch (InvalidOperationException)
                {
                }
                catch (System.ComponentModel.Win32Exception)
                {
                }
                process.Dispose();
            }
            return Task.CompletedTask;
        }

        // The solution folder when a solution is open, else the folder of the
        // active document: the dispatcher walks up from there for .mkod-version.
        // ActivateAsync runs on a background thread, so the DTE and the solution
        // are read on the main thread and the caller continues on the thread pool.
        private static async Task<string> ResolveWorkingDirectoryAsync(CancellationToken token)
        {
            string folder = null;
            try
            {
                await ThreadHelper.JoinableTaskFactory.SwitchToMainThreadAsync(token);
                folder = QueryWorkingDirectory();
            }
            catch (Exception)
            {
                // Fall back to the current directory of the IDE.
            }
            if (!string.IsNullOrEmpty(folder) && Directory.Exists(folder)) return folder;
            return Environment.CurrentDirectory;
        }

        private static string QueryWorkingDirectory()
        {
            ThreadHelper.ThrowIfNotOnUIThread();
            ServiceProvider provider = ServiceProvider.GlobalProvider;
            if (provider == null) return null;
            var solution = provider.GetService(typeof(SVsSolution)) as IVsSolution;
            if (solution != null)
            {
                string directory;
                string solutionFile;
                string userOptions;
                if (solution.GetSolutionInfo(out directory, out solutionFile, out userOptions) == 0 &&
                    !string.IsNullOrEmpty(directory))
                {
                    return directory;
                }
            }
            var dte = provider.GetService(typeof(SDTE)) as EnvDTE.DTE;
            string document = dte?.ActiveDocument?.FullName;
            if (!string.IsNullOrEmpty(document)) return Path.GetDirectoryName(document);
            return null;
        }
    }
}
