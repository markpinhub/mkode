// MkodClassifier.cs - syntax highlighting for .mkod files.
//
// The MKOD language server does not publish semantic tokens, so the colours
// come from this lexical classifier: comments (// and /* */), strings,
// characters, numbers, keywords, the primitive type names and function calls
// are classified with the standard Visual Studio classification types, so the
// colours follow the user's theme and can be changed in Fonts and Colors.
using System;
using System.Collections.Generic;
using System.ComponentModel.Composition;
using System.Text.RegularExpressions;
using Microsoft.VisualStudio.Language.StandardClassification;
using Microsoft.VisualStudio.Text;
using Microsoft.VisualStudio.Text.Classification;
using Microsoft.VisualStudio.Utilities;

namespace MKOD.VisualStudio
{
    [Export(typeof(IClassifierProvider))]
    [ContentType(MkodContentType.Name)]
    [Name("MKOD classifier")]
    internal sealed class MkodClassifierProvider : IClassifierProvider
    {
        [Import]
        internal IClassificationTypeRegistryService ClassificationRegistry = null;

        public IClassifier GetClassifier(ITextBuffer textBuffer)
        {
            if (textBuffer == null) throw new ArgumentNullException(nameof(textBuffer));
            return textBuffer.Properties.GetOrCreateSingletonProperty(
                typeof(MkodClassifier),
                () => new MkodClassifier(textBuffer, ClassificationRegistry));
        }
    }

    /// <summary>Classifies one .mkod text buffer (cached per snapshot).</summary>
    internal sealed class MkodClassifier : IClassifier
    {
        // MKOD 1.0.6 keywords (PROMPT_FOR_AI_MODELS.MD, 4.3) plus the
        // contextual words the grammar highlights as well.
        private static readonly HashSet<string> Keywords = new HashSet<string>(StringComparer.Ordinal)
        {
            "import", "as", "from", "fn", "let", "var", "const", "struct", "class", "enum",
            "interface", "impl", "extern", "return", "if", "elif", "else", "while", "for",
            "in", "match", "case", "default", "break", "continue", "and", "or", "not", "is",
            "void", "pub", "self", "new", "delete", "true", "false", "null", "defer",
            "async", "await",
        };

        private static readonly HashSet<string> TypeNames = new HashSet<string>(StringComparer.Ordinal)
        {
            "i8", "i16", "i32", "i64", "isize", "u8", "u16", "u32", "u64", "usize",
            "byte", "f32", "f64", "bool", "char", "str", "ptr", "ref",
        };


        private static readonly Regex TokenPattern = new Regex(
            @"(?<comment>//[^\r\n]*)" +
            @"|(?<blockcomment>/\*[\s\S]*?(?:\*/|\z))" +
            @"|(?<string>""(?:[^""\\\r\n]|\\.)*"")" +
            @"|(?<character>'(?:[^'\\\r\n]|\\.)')" +
            @"|(?<number>(?<![A-Za-z0-9_])(?:0[xX][0-9A-Fa-f][0-9A-Fa-f_]*|0[bB][01][01_]*" +
            @"|0[oO][0-7][0-7_]*|[0-9][0-9_]*(?:\.[0-9][0-9_]*)?(?:[eE][+-]?[0-9][0-9_]*)?)" +
            @"(?:[uU](?:8|16|32|64))?(?![A-Za-z0-9_]))" +
            @"|(?<identifier>[A-Za-z_][A-Za-z0-9_]*)",
            RegexOptions.Compiled | RegexOptions.CultureInvariant);

        private readonly ITextBuffer _buffer;
        private readonly IClassificationType _keyword;
        private readonly IClassificationType _comment;
        private readonly IClassificationType _string;
        private readonly IClassificationType _character;
        private readonly IClassificationType _number;
        private readonly IClassificationType _type;
        private readonly IClassificationType _method;

        private ITextSnapshot _cachedSnapshot;
        private List<ClassificationSpan> _cachedSpans;

        public MkodClassifier(ITextBuffer buffer, IClassificationTypeRegistryService registry)
        {
            _buffer = buffer;
            _keyword = Find(registry, PredefinedClassificationTypeNames.Keyword);
            _comment = Find(registry, PredefinedClassificationTypeNames.Comment);
            _string = Find(registry, PredefinedClassificationTypeNames.String);
            _character = Find(registry, PredefinedClassificationTypeNames.Character);
            _number = Find(registry, PredefinedClassificationTypeNames.Number);
            _type = Find(registry, PredefinedClassificationTypeNames.Type);
            _method = Find(registry, PredefinedClassificationTypeNames.Method);
        }

        public event EventHandler<ClassificationChangedEventArgs> ClassificationChanged
        {
            add { }
            remove { }
        }

        private static IClassificationType Find(IClassificationTypeRegistryService registry, string name)
        {
            return registry.GetClassificationType(name) ??
                   registry.GetClassificationType(PredefinedClassificationTypeNames.Text);
        }

        public IList<ClassificationSpan> GetClassificationSpans(SnapshotSpan span)
        {
            var result = new List<ClassificationSpan>();
            if (span.IsEmpty) return result;
            List<ClassificationSpan> spans = SpansFor(span.Snapshot);
            int start = span.Start.Position;
            int end = span.End.Position;
            foreach (ClassificationSpan candidate in spans)
            {
                if (candidate.Span.End.Position <= start) continue;
                if (candidate.Span.Start.Position >= end) break;
                result.Add(candidate);
            }
            return result;
        }

        private List<ClassificationSpan> SpansFor(ITextSnapshot snapshot)
        {
            if (ReferenceEquals(_cachedSnapshot, snapshot) && _cachedSpans != null) return _cachedSpans;
            var spans = new List<ClassificationSpan>();
            string text = snapshot.GetText();
            foreach (Match match in TokenPattern.Matches(text))
            {
                IClassificationType type = null;
                if (match.Groups["comment"].Success || match.Groups["blockcomment"].Success)
                {
                    type = _comment;
                }
                else if (match.Groups["string"].Success)
                {
                    type = _string;
                }
                else if (match.Groups["character"].Success)
                {
                    type = _character;
                }
                else if (match.Groups["number"].Success)
                {
                    type = _number;
                }
                else if (match.Groups["identifier"].Success)
                {
                    string word = match.Value;
                    if (Keywords.Contains(word))
                    {
                        type = _keyword;
                    }
                    else if (TypeNames.Contains(word))
                    {
                        type = _type;
                    }
                    else if (IsCall(text, match.Index + match.Length))
                    {
                        type = _method;
                    }
                }
                if (type == null) continue;
                spans.Add(new ClassificationSpan(new SnapshotSpan(snapshot, match.Index, match.Length), type));
            }
            _cachedSnapshot = snapshot;
            _cachedSpans = spans;
            return spans;
        }

        // True when the next non-blank character after an identifier is '(',
        // i.e. the identifier names a function or a method call.
        private static bool IsCall(string text, int index)
        {
            while (index < text.Length && (text[index] == ' ' || text[index] == '\t')) index++;
            return index < text.Length && text[index] == '(';
        }
    }
}

