# Publish an accepted Flatpak

After the source PR is merged, dispatch **Publish accepted Flatpak** on `main`
with its successful **Flatpak package** workflow run ID. The original artifact
source commit must be an ancestor of main and have a successful release-gate
workflow. With a squash merge, build a new candidate on main first.

The publisher downloads the original CI bytes; it does not compile or execute
the application. It verifies the bundle identity, exact metadata, installed
size, digests, runtime, D-Bus ownership and absence of online origin URLs.
It uploads a draft, checks GitHub's asset hashes and then publishes `vX.Y.Z`.
Only x86_64 and aarch64 on the shared KDE 6.11 runtime are accepted together.
The two native builds must use the same official revision and version. Both
source bundles are retained. ARM-specific screenshots and the environment
record use an aarch64 suffix. The release includes a single schema-2 plan.

A maintainer can also publish by choosing the exact merge commit subject
`Publish NkMail Flatpak from run NUMBER`, replacing NUMBER with the reviewed
official run ID. This explicit path requires a current main merge whose
second parent is the accepted source and whose tree is byte-identical.
Ordinary merges do not publish. The read-only package workflow checks the
combined plan and exercises the installed x86_64 application under nested
KWin before publication. Inspect the synthetic previews from both builds.

A matching draft can be resumed only if every existing asset is already uploaded
and identical. A mismatched/incomplete draft stops publication for review.
A published release is never overwritten. The workflow serializes publication
and has repository-content write permission only in the publishing job.

No signing secret is needed for appCatalog's unsigned-publisher mode. Signing
and publishing the appCatalog directory remains a separate maintainer action.
This workflow keeps large transfers on GitHub's build infrastructure.
