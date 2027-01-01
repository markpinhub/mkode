// MkodToolchain.cs - finds the MKOD dispatcher, runs `markk build` and parses
// the compiler diagnostics.
//
// The extension never looks for a specific compiler version: it starts
// <root>\bin\markk.exe, the MKOD dispatcher, in the folder of the project (or
// of the .mkod file). The dispatcher applies the same selection rules as
// everywhere else (--use > MKOD_VERSION > .mkod-version upwards > config.json >
// latest) and starts that version's markk.exe.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Text;
using System.Text.RegularExpressions;

namespace MKOD.VisualStudio
{
    /// <summary>One compiler diagnostic (error MK3006, warning MK3xxx, ...).</summary>
    internal sealed class MkodDiagnostic
    {
        public string Severity { get; set; } = "error";
        public string Code { get; set; } = "";
        public string Message { get; set; } = "";
        public string File { get; set; } = "";
        public int Line { get; set; }
        public int Column { get; set; }

        /// <summary>The text shown in the Error List: "MK3006: message".</summary>
        public string Text => string.IsNullOrEmpty(Code) ? Message : Code + ": " + Message;
    }

    internal sealed class MkodBuildResult
    {
        public bool Started { get; set; }
        public int ExitCode { get; set; }
        public string Output { get; set; } = "";
        public string Error { get; set; } = "";
        public List<MkodDiagnostic> Diagnostics { get; } = new List<MkodDiagnostic>();
        public bool Succeeded => Started && ExitCode == 0;
    }

    internal static class MkodToolchain
    {
        // "error MK3006:" / "warning MK3063:" (compiler/diagnostics/diagnostics.cpp).
        private static readonly Regex HeaderPattern = new Regex(
            @"^(?<severity>error|warning|note|info)\s+(?<code>MK[0-9]+):?\s*$",
            RegexOptions.Compiled | RegexOptions.CultureInvariant | RegexOptions.IgnoreCase);

        /// <summary>The MKOD installation root: MKOD_HOME or %LOCALAPPDATA%\mkod.</summary>
        public static string InstallRoot()
        {
            string home = Environment.GetEnvironmentVariable("MKOD_HOME");
            if (!string.IsNullOrEmpty(home)) return home;
            string local = Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData);
            if (string.IsNullOrEmpty(local))
            {
                local = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.UserProfile),
                                     "AppData", "Local");
            }
            return Path.Combine(local, "mkod");
        }

        /// <summary>
        /// The MKOD dispatcher: &lt;root&gt;\bin\markk.exe, else markk.exe on PATH.
        /// Returns null when MKOD is not installed.
        /// </summary>
        public static string FindMarkk()
        {
            string root = InstallRoot();
            if (!string.IsNullOrEmpty(root))
            {
                string dispatcher = Path.Combine(root, "bin", "markk.exe");
                if (File.Exists(dispatcher)) return dispatcher;
            }
            string path = Environment.GetEnvironmentVariable("PATH") ?? "";
            foreach (string entry in path.Split(';'))
            {
                string dir = entry.Trim().Trim('"');
                if (dir.Length == 0) continue;
                try
                {
                    string candidate = Path.Combine(dir, "markk.exe");
                    if (File.Exists(candidate)) return candidate;
                }
                catch (ArgumentException)
                {
                    // An invalid PATH entry is simply skipped.
                }
            }
            return null;
        }

        /// <summary>The executable `markk build` produces for a source file.</summary>
        public static string OutputExecutable(string sourceFile)
        {
            string folder = Path.GetDirectoryName(Path.GetFullPath(sourceFile));
            string name = Path.GetFileNameWithoutExtension(sourceFile);
            return Path.Combine(folder, "bin", name + ".exe");
        }

        /// <summary>Runs `markk build &lt;file&gt; -o &lt;file&gt;\bin\&lt;name&gt;.exe`.</summary>
        public static MkodBuildResult Build(string markk, string sourceFile)
        {
            string exe = OutputExecutable(sourceFile);
            string folder = Path.GetDirectoryName(Path.GetFullPath(sourceFile));
            string arguments = "build " + Quote(sourceFile) + " -o " + Quote(exe);
            MkodBuildResult result = Run(markk, arguments, folder, 300000);
            result.Diagnostics.AddRange(ParseDiagnostics(result.Output, sourceFile));
            return result;
        }

        /// <summary>Runs the dispatcher with the given arguments in `folder`.</summary>
        public static MkodBuildResult Run(string markk, string arguments, string folder, int timeoutMs)
        {
            var result = new MkodBuildResult();
            var info = new ProcessStartInfo
            {
                FileName = markk,
                Arguments = arguments,
                WorkingDirectory = string.IsNullOrEmpty(folder) ? Environment.CurrentDirectory : folder,
                UseShellExecute = false,
                CreateNoWindow = true,
                RedirectStandardOutput = true,
                RedirectStandardError = true,
                StandardOutputEncoding = Encoding.UTF8,
                StandardErrorEncoding = Encoding.UTF8,
            };
            var output = new StringBuilder();
            using (var process = new Process { StartInfo = info })
            {
                process.OutputDataReceived += (sender, e) => { if (e.Data != null) lock (output) output.AppendLine(e.Data); };
                process.ErrorDataReceived += (sender, e) => { if (e.Data != null) lock (output) output.AppendLine(e.Data); };
                try
                {
                    if (!process.Start())
                    {
                        result.Error = "markk could not be started: " + markk;
                        return result;
                    }
                }
                catch (Exception ex)
                {
                    result.Error = "markk could not be started: " + ex.Message;
                    return result;
                }
                result.Started = true;
                process.BeginOutputReadLine();
                process.BeginErrorReadLine();
                if (!process.WaitForExit(timeoutMs))
                {
                    try { process.Kill(); } catch { }
                    result.Error = "markk did not finish within " + (timeoutMs / 1000) + " seconds.";
                    result.ExitCode = -1;
                }
                else
                {
                    process.WaitForExit();
                    result.ExitCode = process.ExitCode;
                }
            }
            result.Output = output.ToString();
            return result;
        }

        /// <summary>
        /// Parses the multi-line compiler diagnostics:
        /// <code>
        /// error MK3006:
        /// Type mismatch in 'answer': expected 'i32', found 'str'.
        ///
        /// File: main.mkod
        /// Line: 6
        /// Column: 23
        /// </code>
        /// </summary>
        public static List<MkodDiagnostic> ParseDiagnostics(string output, string defaultFile)
        {
            var diagnostics = new List<MkodDiagnostic>();
            if (string.IsNullOrEmpty(output)) return diagnostics;
            string[] lines = output.Replace("\r\n", "\n").Replace('\r', '\n').Split('\n');
            MkodDiagnostic current = null;
            for (int i = 0; i < lines.Length; i++)
            {
                string line = lines[i].TrimEnd();
                Match header = HeaderPattern.Match(line.Trim());
                if (header.Success)
                {
                    current = new MkodDiagnostic
                    {
                        Severity = header.Groups["severity"].Value.ToLowerInvariant(),
                        Code = header.Groups["code"].Value.ToUpperInvariant(),
                        File = defaultFile ?? "",
                    };
                    diagnostics.Add(current);
                    int next = i + 1;
                    while (next < lines.Length && lines[next].Trim().Length == 0) next++;
                    if (next < lines.Length)
                    {
                        current.Message = lines[next].Trim();
                        i = next;
                    }
                    continue;
                }
                if (current == null) continue;
                if (line.StartsWith("File: ", StringComparison.Ordinal))
                {
                    current.File = line.Substring(6).Trim();
                }
                else if (line.StartsWith("Line: ", StringComparison.Ordinal))
                {
                    int value;
                    if (int.TryParse(line.Substring(6).Trim(), out value)) current.Line = value;
                }
                else if (line.StartsWith("Column: ", StringComparison.Ordinal))
                {
                    int value;
                    if (int.TryParse(line.Substring(8).Trim(), out value)) current.Column = value;
                }
            }
            return diagnostics;
        }

        /// <summary>Quotes one argument for the Windows command line.</summary>
        public static string Quote(string value)
        {
            if (string.IsNullOrEmpty(value)) return "\"\"";
            if (value.IndexOf(' ') < 0 && value.IndexOf('\t') < 0 && value.IndexOf('"') < 0) return value;
            return "\"" + value.Replace("\"", "\\\"") + "\"";
        }
    }
}

