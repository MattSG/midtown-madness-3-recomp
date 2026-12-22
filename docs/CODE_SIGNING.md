# Code signing policy

Free code signing provided by [SignPath.io](https://about.signpath.io), certificate by
[SignPath Foundation](https://signpath.org).

**Status:** SignPath Foundation has not approved the project yet, so current releases are unsigned.

- **What is signed:** `mm3-builder-windows.exe`, built from [builder/](../builder) on GitHub-hosted
  runners by [release-builder.yml](../.github/workflows/release-builder.yml). The game itself is
  compiled on your PC from your own disc and is not signed.
- **Authors, reviewers and approvers:** [MattSG](https://github.com/MattSG). Pull requests from
  anyone else are reviewed before merging, and every signing request is approved by hand.
- **Privacy:** This program will not transfer any information to other networked systems unless
  specifically requested by the user or the person installing or operating it. **Build** downloads
  the source, its submodules and build dependencies from their hosts, such as GitHub and PyPI;
  [GitHub's](https://docs.github.com/site-policy/privacy-policies/github-general-privacy-statement)
  and [PyPI's](https://policies.python.org/pypi.org/Privacy-Notice/) privacy policies apply.

## Maintainer setup

1. Turn on multi-factor authentication for GitHub and SignPath, then apply at
   [signpath.org/apply](https://signpath.org/apply).
2. In the SignPath project, link the GitHub.com trusted build system, paste
   [artifact-configuration.xml](../.signpath/artifact-configuration.xml) as the default artifact
   configuration, and require manual approval in the release signing policy.
3. In the GitHub repository, add the secret `SIGNPATH_API_TOKEN` (a submitter's token) and the variables
   `SIGNPATH_PROJECT_SLUG`, `SIGNPATH_SIGNING_POLICY_SLUG` and, last, `SIGNPATH_ORGANIZATION_ID`,
   which switches signing on.
4. Remove the status line above. Run **Release builder** by hand with **force** ticked and approve
   the request in SignPath within five hours; without approval nothing is released.
