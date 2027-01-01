// MkodEditorContext.cs - the "a .mkod file is being edited" UI context.
//
// The F5 / Ctrl+F5 key bindings of MKODPackage.vsct are scoped to this context,
// so they only replace the IDE shortcuts while a .mkod document has focus. The
// context is activated when the first MKOD text view opens and deactivated when
// the last one closes.
using System;
using System.Collections.Generic;
using System.ComponentModel.Composition;
using Microsoft.VisualStudio.Shell;
using Microsoft.VisualStudio.Text.Editor;
using Microsoft.VisualStudio.Utilities;

namespace MKOD.VisualStudio
{
    internal static class MkodEditorContext
    {
        // Must match guidMkodEditorContext in MKODPackage.vsct.
        public static readonly Guid Guid = new Guid("b3e6f2c4-5a71-4d38-9c02-6f8e1a4d7b95");

        public static void SetActive(bool active)
        {
            // UIContext.IsActive is an IDE service: it may only be touched on the
            // main thread. The assertion stays outside the try block so an
            // unexpected caller is reported instead of being swallowed.
            ThreadHelper.ThrowIfNotOnUIThread();
            try
            {
                UIContext context = UIContext.FromUIContextGuid(Guid);
                if (context != null) context.IsActive = active;
            }
            catch (Exception)
            {
                // The key bindings stay inactive; the Tools menu commands remain.
            }
        }
    }

    [Export(typeof(IWpfTextViewCreationListener))]
    [ContentType(MkodContentType.Name)]
    [TextViewRole(PredefinedTextViewRoles.Document)]
    internal sealed class MkodEditorContextListener : IWpfTextViewCreationListener
    {
        private static readonly HashSet<IWpfTextView> Views = new HashSet<IWpfTextView>();

        public void TextViewCreated(IWpfTextView textView)
        {
            // MEF creates text views on the main thread and Closed is raised there.
            ThreadHelper.ThrowIfNotOnUIThread();
            lock (Views)
            {
                Views.Add(textView);
            }
            MkodEditorContext.SetActive(true);
            textView.Closed += OnClosed;
        }

        private static void OnClosed(object sender, EventArgs e)
        {
            ThreadHelper.ThrowIfNotOnUIThread();
            var view = sender as IWpfTextView;
            if (view == null) return;
            bool empty;
            lock (Views)
            {
                Views.Remove(view);
                empty = Views.Count == 0;
            }
            if (empty) MkodEditorContext.SetActive(false);
        }
    }
}
