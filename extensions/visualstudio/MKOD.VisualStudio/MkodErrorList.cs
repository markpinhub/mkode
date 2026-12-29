// MkodErrorList.cs - the compiler diagnostics of `markk build` in the Error List.
//
// The language client already publishes the diagnostics of the open file; the
// Build command adds the diagnostics of the build output as well, so a build
// of a file that is not open (or a build that fails before the language server
// sees the edit) is listed too. Double-clicking an entry opens the file at the
// line and column of the diagnostic.
using System;
using System.IO;
using Microsoft.VisualStudio.Shell;

namespace MKOD.VisualStudio
{
    internal sealed class MkodErrorListProvider : ErrorListProvider
    {
        public MkodErrorListProvider(IServiceProvider provider) : base(provider)
        {
            ProviderName = "MKOD";
            ProviderGuid = new Guid("5c3e8b74-1f2a-4d6c-8e9b-3a7d2c4f6e18");
        }
    }

    /// <summary>Fills the Error List with the diagnostics of one build.</summary>
    internal sealed class MkodErrorList
    {
        private readonly MkodErrorListProvider _provider;

        public MkodErrorList(IServiceProvider provider)
        {
            _provider = new MkodErrorListProvider(provider);
        }

        public void Clear()
        {
            _provider.SuspendRefresh();
            try
            {
                _provider.Tasks.Clear();
            }
            finally
            {
                _provider.ResumeRefresh();
            }
        }

        /// <summary>Replaces the MKOD tasks with the diagnostics of one build.</summary>
        public void Publish(System.Collections.Generic.IEnumerable<MkodDiagnostic> diagnostics,
                            string defaultFile)
        {
            Clear();
            _provider.SuspendRefresh();
            try
            {
                foreach (MkodDiagnostic diagnostic in diagnostics)
                {
                    string file = diagnostic.File;
                    if (string.IsNullOrEmpty(file)) file = defaultFile;
                    if (!string.IsNullOrEmpty(file) && !Path.IsPathRooted(file))
                    {
                        string baseFolder = string.IsNullOrEmpty(defaultFile)
                            ? ""
                            : Path.GetDirectoryName(Path.GetFullPath(defaultFile));
                        if (!string.IsNullOrEmpty(baseFolder))
                        {
                            file = Path.GetFullPath(Path.Combine(baseFolder, file));
                        }
                    }
                    var task = new ErrorTask
                    {
                        Category = TaskCategory.BuildCompile,
                        ErrorCategory = diagnostic.Severity == "warning"
                            ? TaskErrorCategory.Warning
                            : TaskErrorCategory.Error,
                        Document = file ?? "",
                        Line = Math.Max(0, diagnostic.Line - 1),
                        Column = Math.Max(0, diagnostic.Column - 1),
                        Text = diagnostic.Text,
                    };
                    task.Navigate += OnNavigate;
                    _provider.Tasks.Add(task);
                }
            }
            finally
            {
                _provider.ResumeRefresh();
            }
            if (_provider.Tasks.Count > 0) _provider.Show();
        }

        private static void OnNavigate(object sender, EventArgs e)
        {
            // The Error List raises Navigate on the main thread.
            ThreadHelper.ThrowIfNotOnUIThread();
            var task = sender as ErrorTask;
            if (task == null) return;
            Navigate(task.Document, task.Line + 1, task.Column + 1);
        }

        private static void Navigate(string file, int line, int column)
        {
            ThreadHelper.ThrowIfNotOnUIThread();
            if (string.IsNullOrEmpty(file) || !File.Exists(file)) return;
            try
            {
                var dte = Package.GetGlobalService(typeof(EnvDTE.DTE)) as EnvDTE.DTE;
                if (dte == null) return;
                EnvDTE.Window window = dte.ItemOperations.OpenFile(file, EnvDTE.Constants.vsViewKindTextView);
                var selection = window?.Document?.Selection as EnvDTE.TextSelection;
                if (selection == null) return;
                if (line < 1) line = 1;
                if (column < 1) column = 1;
                selection.MoveToLineAndOffset(line, column);
            }
            catch (Exception)
            {
                // Navigation is best effort: the Error List still shows the entry.
            }
        }
    }
}
