# Contributing

## The one rule that cannot bend: only original work

This project must stay legal for everyone who uses it. So, for any plugin we take inspiration from:

- **Do not** decompile, disassemble or debug it, or read leaked or decompiled source.
- **Do not** copy its code, presets, texts, graphics, layout or name, even with changes.
- **Do** use its public manual to learn what job it does, and your ears to judge ours.
- **Do** write the processing from published sources (papers, books, standards) and name them in a comment.
- Code from another open source project is welcome only if its licence allows it in an MIT project. Keep its notice and add
  it to [THIRD_PARTY.md](THIRD_PARTY.md).
- Audio files need a licence that clearly allows redistribution. See [resources/ir](resources/ir/README.md)
  and [resources/samples](resources/samples/README.md).

If you have seen the private source of a commercial plugin, please work on a different one here.

## What makes a plugin fit

- It does one job, and someone new understands it in a minute.
- No added latency by default. If a feature needs some, it is optional and reported to the host.
- The audio thread never allocates memory, locks, or touches files.
- Defaults are useful, or do nothing at all.

## Working on the code

1. Branch from `main`: `feature/...`, `fix/...` or `docs/...`.
2. Build and test with the presets in the [README](README.md#building). Before a pull request also run the sanitizers:
   `cmake --preset sanitize && cmake --build --preset sanitize && ctest --preset sanitize`.
3. Format with `clang-format -i` (settings are in the repository).
4. Every sound-changing fix or feature comes with a test that measures it.
5. Write commits like `gate: keep hold time across tempo changes`: the area, then what changes.
6. Add a line to [CHANGELOG.md](CHANGELOG.md) if users will notice.

Pull requests need a green CI and one review. `main` must always build.

## Never change these once released

Hosts store them in people's projects: plugin ids, Audio Unit codes, parameter ids and keys, the meaning of a stored value,
and the order of existing choices in a list. Add new ones at the end instead.

## Releasing

1. Set the version in `CMakeLists.txt`. In `CHANGELOG.md`, move what is under "Unreleased" to a heading for that version.
2. Merge, then tag: `git tag v0.2.0 && git push origin v0.2.0`.
3. CI builds and tests everything again, installs each package on a clean computer, and prepares a draft release.
4. Try the files in a DAW, then publish the draft.

## Being decent

Be kind and assume good intentions. Criticise code, not people. Harassment is not tolerated, and maintainers may remove
comments or people to keep this a good place to work.
