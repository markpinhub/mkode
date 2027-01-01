// MKODPackage.cs - the Visual Studio package of the MKOD extension.
//
// The package registers the command set (MKOD: Build / Build and Run / Run) and
// loads when a solution is open or when a command is invoked. The language
// server client, the content type and the classifier are MEF components of the
// same assembly and need no package.
using System;
using System.Runtime.InteropServices;
using System.Threading;
using Microsoft.VisualStudio.Shell;
using Microsoft.VisualStudio.Shell.Interop;
using Task = System.Threading.Tasks.Task;

namespace MKOD.VisualStudio
{
    [PackageRegistration(UseManagedResourcesOnly = true, AllowsBackgroundLoading = true)]
    [Guid(PackageGuidString)]
    [ProvideMenuResource("Menus.ctmenu", 1)]
    [ProvideAutoLoad(UIContextGuids80.NoSolution, PackageAutoLoadFlags.BackgroundLoad)]
    [ProvideAutoLoad(UIContextGuids80.SolutionExists, PackageAutoLoadFlags.BackgroundLoad)]
    public sealed class MKODPackage : AsyncPackage
    {
        // Must match guidMKODPackage in MKODPackage.vsct.
        public const string PackageGuidString = "6f2d4a10-3c5b-4e7a-9d18-5b0e7c2a9f31";

        protected override async Task InitializeAsync(CancellationToken cancellationToken,
                                                      IProgress<ServiceProgressData> progress)
        {
            await JoinableTaskFactory.SwitchToMainThreadAsync(cancellationToken);
            await MkodCommands.InitializeAsync(this);
        }
    }
}
