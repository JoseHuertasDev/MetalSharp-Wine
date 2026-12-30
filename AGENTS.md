# BlackWine fork workflow

## Development

- Keep Wine on `blackwine/wine` and FEX on `blackwine/fex` in
  `JoseHuertasDev/MetalSharp-Wine`. Keep build scripts, submodule references
  and patch exports on the fork's `main`. Use a pull request for main.
- Start each feature or upstream trial from its component's development
  branch. Use short-lived topic branches. Keep old release tags immutable
  and preserve existing history. Never force-push a shared branch.
- Before each beta, compare both branches with `source/wine` and `source/fex`
  at `metalsharp/MetalSharp-Wine`. Check for changes already contributed
  upstream, later fixes and reversions. Merge compatible updates or bring
  over selected commits with their dependencies. Test them before promotion.
  Keep upstream submissions separate and follow CONTRIBUTING.md.

## Promotion and releases

1. Build the affected runtime in isolation and compare against the last
   known good tags. Exercise both guest architectures, frame pacing, Sony
   controller input through HID and XInput, Wine Mono, Dock activation and
   independent shutdown of apps sharing a prefix. Avoid game-specific rules.
2. Advance the matching development branch after validation. From a clean
   branch based on the fork's current main, run `python3 scripts/pins.py update`.
   Review all updated submodules and exported patches, including unrelated
   pins that moved upstream. Sync existing submodule URLs before updating.
3. Run `python3 scripts/pins.py check --base origin/main --worktree`.
   Replay new patches against the previous source trees and compare the
   results to the new pins. Do not apply duplicate patches when merging
   histories. Submit the main update for review.
4. Use annotated `wine-beta.N` and `fex-beta.N` tags for tested revisions.
   BlackWine records these tags in its own `sources.lock`. Keep the previous
   tag if a component did not change. Verify the remote commits before
   packaging. Never move an existing release tag to a newer branch tip.

The initial development trees match `wine-beta.16` and `fex-beta.16`.
FEX commit `6efed338` remains in history for separate per-thread TSO testing.
Re-evaluate it independently before restoring that behavior.
