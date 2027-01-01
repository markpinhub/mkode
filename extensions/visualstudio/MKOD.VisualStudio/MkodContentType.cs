// MkodContentType.cs - the .mkod content type.
//
// Visual Studio maps the .mkod extension to the "mkod" content type; the
// classifier (syntax highlighting) and the language client (markk lsp) are
// exported for that content type, so opening a .mkod file activates both.
using System.ComponentModel.Composition;
using Microsoft.VisualStudio.Text;
using Microsoft.VisualStudio.Utilities;

namespace MKOD.VisualStudio
{
    /// <summary>The names the MKOD MEF exports use.</summary>
    internal static class MkodContentType
    {
        /// <summary>The content type of a .mkod file.</summary>
        public const string Name = "mkod";

        /// <summary>The extension Visual Studio maps to <see cref="Name"/>.</summary>
        public const string FileExtension = ".mkod";
    }

    // The MEF exports that register the content type and the .mkod extension.
    internal sealed class MkodDefinitions
    {
        [Export(typeof(ContentTypeDefinition))]
        [Name(MkodContentType.Name)]
        [BaseDefinition("code")]
        internal ContentTypeDefinition MkodContentTypeDefinition = null;

        [Export(typeof(FileExtensionToContentTypeDefinition))]
        [FileExtension(MkodContentType.FileExtension)]
        [ContentType(MkodContentType.Name)]
        internal FileExtensionToContentTypeDefinition MkodFileExtensionDefinition = null;
    }
}
