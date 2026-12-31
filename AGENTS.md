AI must not be used to generate code for contributions to this project.

# FEX contributions to BlackWine

Open BlackWine PRs against **`JoseHuertasDev/MetalSharp-Wine:blackwine/fex`**.
Use `origin` for `JoseHuertasDev/MetalSharp-Wine` and `upstream` for `metalsharp/MetalSharp-Wine`.
Check the base repository in GitHub before submitting a PR.

## Everyday changes

1. Fetch `origin` and create a topic branch from `origin/blackwine/fex`.
2. Push only the topic branch to `origin`. Describe the change and test results in the PR.
3. Leave the merge to the maintainer. Send contributions to the original project separately.

MetalSharp’s `main` tracks the assembled project. For a specific release, read the submodule commit at `src/FEX` in that release. The fork’s `source/*` copies may lag upstream. Keep Wine and FEX in separate PRs. Avoid versioned beta branches for new work.

## Importing upstream changes

Start a fresh sync branch from `origin/blackwine/fex`. Fetch `upstream/source/fex`
and merge the selected revision into the sync branch. Preserve BlackWine fixes.
Record the upstream SHA and build a BlackWine test app for game checks before merging.
Use the same PR base as above.

BlackWine builds use the `FEX_TAG` entry in `JoseHuertasDev/blackwine`’s
`sources.lock`. After testing, publish a new annotated tag on the fork and
update the pin in a separate BlackWine PR. Never move a published tag.
