# Contributing

PCG Extended Toolkit (PCGEx) is a multiplatform plugin that is expected to work on `Linux`, `macOS` and `Windows` at the very least. It is regularly packaged and pushed to FAB, and must pass certain validations to be published.

That last part shapes most of this document: FAB builds configurations a Windows editor build never exercises, and a PR that compiles on your machine can still block a release. The rules below exist to catch that before review.

- [Before you start](#before-you-start)
- [Branches and engine versions](#branches-and-engine-versions)
- [What a PR must pass](#what-a-pr-must-pass)
- [Hard rules](#hard-rules)
- [Repository layout](#repository-layout)
- [House style](#house-style)
- [Don't break saved graphs](#dont-break-saved-graphs)
- [Anatomy of a node](#anatomy-of-a-node)
- [Commits and pull requests](#commits-and-pull-requests)
- [Checklist](#checklist)

## Before you start

- **Bug fixes and small improvements**: open a PR directly.
- **New nodes, new modules, or anything that changes existing behavior**: open an issue or ask on [Discord](https://discord.gg/mde2vC5gbE) first. It is much cheaper to agree on the shape of a feature than to rework a finished PR.
- **Bugs you don't intend to fix yourself**: use the [bug report template](.github/ISSUE_TEMPLATE/bug_report.md).
- **Security issues**: see [SECURITY.md](SECURITY.md), not the public tracker.

Everyone taking part is expected to follow the [Code of Conduct](CODE_OF_CONDUCT.md).

## Branches and engine versions

**Fork `main` and open your PR against `main`. Don't PR on the per-version branches if they're current.**

| Branch | Role |
|---|---|
| `main` | Development branch. Compiles against the latest launcher engine binaries, currently `5.8`. |
| `5.x` | Stable branch for that engine version. Fed from `main` by the maintainer. |
| `5.x-mini`, `FAB-5.x` | Distribution branches (minified codebase, FAB submissions). Never target them. |

PCGEx is actively maintained for `5.8+`. Backports to the previous engine version are done by the maintainer when Epic's APIs allow it; you don't need to port your change yourself, but say so in the PR if you know it relies on an API that only exists in the latest engine.

When code genuinely has to differ per engine version, gate it with `PCGEX_ENGINE_VERSION` from `PCGExVersion.h` (`507` is 5.7, `508` is 5.8), never with a hand-rolled check.

## What a PR must pass

For the engine version `main` targets:

1. **The plugin compiles for the editor.**
2. **A project using the plugin packages without errors or warnings.** This is a non-editor target, where everything under `#if WITH_EDITOR` disappears.
3. **The plugin packages *as a plugin*.** This is different from packaging a project:
   ```
   RunUAT.bat BuildPlugin -Plugin="<path>\PCGExtendedToolkit.uplugin" -Package="<output dir>"
   ```
4. **The pre-flight script reports no errors.** From the plugin root:
   ```
   python Scripts/fab-preflight.py
   python Scripts/pcgex-lint.py
   ```
   `fab-preflight.py` is a static check for the failures that only show up on FAB: Clang-only diagnostics, missing includes that Unity Build and the shared PCH hide, mismatched `WITH_EDITOR` guards, include paths with the wrong case, and so on. `pcgex-lint.py` checks a few PCG runtime-correctness patterns. Both take `--list` to describe every check. A non-zero exit is a blocker; warnings are latent hazards worth reading.

If you can only build on one platform, say which one in the PR. The pre-flight script is there precisely because most contributors can't build all three.

Two cheap ways to get closer to what FAB compiles:

- **Build without PCH.** Set the environment variable `PCGEX_NO_PCH=1`, or create an empty `Config/.noPCH` file in the plugin, then rebuild. Missing includes surface immediately.
- **Build from a clean `Intermediate`.** Unity Build groups `.cpp` files differently on a clean build, which exposes headers that only compiled because of a lucky neighbour.

If you edit one of the scripts in `Scripts/`, run it with `--selftest` afterwards. A detector that silently stops matching reports "clean" over a real defect.

## Hard rules

### No new third-party libraries

Contributions must not include or rely on any other third-party library integrated into the codebase. It's complex enough as is. The two vendored libraries (Delaunator, Clipper2) are patched copies; don't re-vendor or "update" them as part of an unrelated change.

### Copyright notice

All files (`.h`, `.cpp`, `.cs`) **must** have a copyright notice at the very top, before any other text. *(FAB requires it and has automated checks.)*

For new files:
```
// Copyright {Year} {Your Name} and contributors
// Released under the MIT license https://opensource.org/license/MIT/
```

When modifying an existing file, leave the original notice alone and add a line below it:
```
// Copyright {Year} {Original Owner Name} and contributors
// Released under the MIT license https://opensource.org/license/MIT/
// * {DD/MM/YY} {Your Name} {Short description of the contribution}
```

### Saved graphs keep working

Users have thousands of graphs saved against the current property names, enum values and defaults. A change that silently alters what an existing graph produces is the hardest kind of bug to diagnose. See [Don't break saved graphs](#dont-break-saved-graphs).

## Repository layout

```
Config/     Plugin config: core redirects, module list, plugin dependencies
Scripts/    Pre-flight, lint and .uplugin generation
Source/     One folder per module
```

Modules fall into three groups:

- **Core** (`PCGExCore`, `PCGExFoundations`, `PCGExGraphs`, `PCGExFilters`, `PCGExBlending`, `PCGExCollections`, ...): the framework and shared building blocks.
- **Elements** (`PCGExElements<Domain>`): the nodes, grouped by domain: `Paths`, `Clusters`, `Sampling`, `Topology`, and so on.
- **Editor** (`<Module>Editor`): details customizations, tooling and anything else that must not ship in a runtime build.

Dependencies only flow downwards: element modules depend on core modules, editor modules depend on their runtime module, never the reverse.

Inside a module, headers live under `Public/` and implementations under `Private/`, mirroring each other (`Public/Elements/PCGExMovePivot.h`, `Private/Elements/PCGExMovePivot.cpp`).

A new node almost always belongs in an existing element module. If you think you need a new module, discuss it first. If one is agreed on:

- Start from an existing module's `Build.cs` and keep its settings as they are (Unity, the PCH switch, `ShortName`, IWYU).
- Add the module to `Config/PCGExSubModulesConfig.ini`, declare any external plugin it needs in `Config/PluginsDeps.ini`, and regenerate the `.uplugin` with `Scripts/RunGeneratePCGExUplugin`. The `.uplugin` module list is generated, don't edit it by hand.

## House style

The baseline is Epic's coding standard: tabs, braces on their own line, `U`/`A`/`F`/`T`/`E` prefixes. What follows is what PCGEx adds on top, or what gets missed most often.

### Naming

- Reflected types and anything at global scope carry the `PCGEx` prefix: `UPCGExMovePivotSettings`, `FPCGExUVW`, `EPCGExPointBoundsSource`.
- **Enums that will be displayed in the editor** (any enum used in a `UPROPERTY`, or that isn't in its own namespace) are prefixed `EPCGEx` and not just `E`. A plain `E` prefix is fine only for a non-reflected enum nested in a `PCGEx...` namespace or a class.
- Non-reflected helpers go in a namespace named after their feature (`PCGExMovePivot::FProcessor`), and drop the prefix inside it.
- Give enumerators a `UMETA(DisplayName = "...", ToolTip = "...")`. The tooltip is where per-value documentation lives.

### Files

- The copyright notice comes first, then `#pragma once`.
- In a reflected header, `.generated.h` is the last include.
- Include what you use. Don't rely on a header reaching you through `CoreMinimal.h`, the PCH, or another file in the same module; that is the single most common FAB failure.
- Spell include paths with the exact case of the file on disk. Windows doesn't care; macOS and Linux do.
- Forward declarations are standalone statements at the top of the file, never inline in a parameter list (`void Foo(class UBar* Bar)`).
- When a `.cpp` implements several classes, wrap each in `#pragma region ClassName` / `#pragma endregion` rather than comment banners.
- Line endings are LF. `.gitattributes` enforces this, so don't override it locally.

### Cross-platform

Everything must compile under MSVC, Clang and GCC with warnings as errors. The usual suspects:

- **No anonymous namespaces and no file-scope `static` functions in `.cpp` files.** Unity Build concatenates a module's `.cpp` files into one translation unit, so two files with a same-named "local" helper collide. Use a named namespace matching the file:
  ```cpp
  namespace PCGExFusePoints
  {
  	void Helper() { ... }
  }
  ```
- **No MSVC-only extensions.** `FORCEINLINE` instead of `__forceinline`, `THIRD_PARTY_INCLUDES_START/END` instead of `#pragma warning`, no anonymous structs in unions.
- **No tautological null checks.** Testing `this`, an address-of expression, or the result of a function that can't return null (`NewObject`, `CastChecked`, a dereferenced `TObjectIterator`) is an error under Clang.
- **Constructor initializer lists follow member declaration order.**
- **No mixed signed/unsigned comparisons.** Use matching types or an explicit cast.
- **No type punning through pointer casts.** Use `FMemory::Memcpy`.
- **No global-scope names that collide with macOS typedefs**: `Point`, `Rect`, `Size`, `Style`, `Handle`, `Ptr`, `Duration`... Keep them in a namespace.
- Prefer UE's platform abstraction macros and types over anything compiler-specific.

### Editor versus runtime

- A member declared under `#if WITH_EDITOR` must be defined under one too, and the other way around. A non-editor target drops the declaration and the orphaned definition stops compiling.
- Runtime modules must not call editor-only engine API outside a guard. If a feature is editor-only as a whole, it belongs in an editor module.

### Threading

PCGEx does its work **off the game thread**, and `ProcessPoints` / `PCGEX_SCOPE_LOOP` bodies run on several threads at once. Never:

- Call `LoadSynchronous()`. Use `PCGExHelpers::LoadBlocking_AnyThread()` from `PCGExStreamingHelpers.h`.
- Call game-thread-only API without marshalling to the game thread.
- Create UObjects during processing. Do it in `Boot` / `PostBoot`.
- Mutate shared state from a parallel loop.

```cpp
PCGEX_SCOPE_LOOP(Index)
{
	Buffer->GetMutable(Index) = Value; // Fine: each iteration writes its own index
	SharedValue = X;                   // Data race
}
```

Pre-allocate buffers, write to unique indices, read shared data as immutable.

### Hot paths

Point and cluster loops are where the time goes. Validate during initialization, not per iteration:

```cpp
// During Boot / Process: warn, and don't schedule the work at all
if (!Buffer.IsValid())
{
	PCGE_LOG_C(Warning, GraphAndLog, Context, FTEXT("..."));
	return false;
}

// In the loop: the invariant holds, no branch
PCGEX_SCOPE_LOOP(Index)
{
	Buffer->SetValue(Index, X);
}
```

By the time `ProcessPoints` runs, every resource it touches must already be valid. Don't allocate, lock or look anything up by name inside the loop if it can be hoisted out of it.

### PCG data access

`FPCGPoint` and `UPCGPointData` are deprecated. Read and write through `UPCGBasePointData` and its value ranges:

```cpp
TConstPCGValueRange<FTransform> InTransforms = InData->GetConstTransformValueRange();
TPCGValueRange<FTransform> OutTransforms = OutData->GetTransformValueRange();
OutTransforms[Index] = NewTransform;
```

Before writing a helper, look for an existing one. Facades, buffers, attribute broadcasters, settings values, sorting, blending, matching and filter plumbing all exist already in the core modules, and a second implementation of the same thing is a maintenance cost even when it works.

### Properties and tooltips

- Every `UPROPERTY` has a `Category` (`Settings` by default).
- The `/** ... */` comment above a property becomes its tooltip, so write it for the person using the node, not for the person reading the code. One or two sentences; put per-value detail on the enum's own `UMETA` tooltips rather than repeating it on each property that uses the enum.
- Mark properties that make sense as per-node overrides with `meta=(PCG_Overridable)`.
- Tell the user when something is wrong. A node that silently outputs nothing is a support request; report through `PCGE_LOG` / `PCGE_LOG_C` so the message lands on the node.

### Comments

A comment explains the code **as it stands now**, to a reader with no memory of how it got that way.

- Default to no comment. When one is warranted, default to one line.
- Worth writing down: non-obvious invariants, thread and call-order contracts, engine API gotchas (name the API), and deliberate absences ("not X, because Y").
- Not worth writing down: what the next line does, how the bug was found, what the code used to look like. Git history holds that story.

```cpp
// WRONG: a story where the reader needed a rule
// This used to be gated on a hover candidate, but the action bar is always on, so gating
// its creation left the mode with no bar until the user first hovered a container...

// RIGHT: the same load-bearing fact
// Not gated on a gesture candidate: the bar is always on. Children own their own visibility.
```

## Don't break saved graphs

### Names are serialized

Class, struct, property and enumerator **identifiers** are what gets written to disk.

- **Renaming or moving a class, struct, property or enum** requires a matching redirect in `Config/DefaultPCGExtendedToolkit.ini`, in the same PR.
- **Renaming an enumerator** is worse than it looks: a reflected enum is saved by enumerator *name*, not by number, so a renamed token silently resolves to the wrong value in every saved asset. If you want different wording, change `UMETA(DisplayName)` and leave the token alone. If the token really has to change, ship an `+EnumRedirects` entry with it, and never reuse the old name for something else.
- **Never renumber or reorder existing enum values.** New values are appended.
- A `switch` over an enum that drives behavior gets a `default:` arm that fails loudly, so an unresolved value doesn't quietly take whichever case happens to be empty.

### Changing a setting

If a setting has to change shape (new type, split in two, different meaning), migrate the old data instead of dropping it:

1. Keep the old property as `<Name>_DEPRECATED` with `UPROPERTY(meta=(DeprecatedProperty, ScriptNoExport))`.
2. Bump `PCGExVersion::Latest` in `PCGExVersion.h`.
3. Move the old value across in the node's `PCGExApplyDeprecation` override, gated on that new version:
   ```cpp
   #if WITH_EDITOR
   void UPCGExMyNodeSettings::PCGExApplyDeprecation(UPCGNode* InOutNode)
   {
   	PCGEX_IF_VERSION_LOWER(1, 78, 9)
   	{
   		NewSetting = OldSetting_DEPRECATED;
   	}
   	Super::PCGExApplyDeprecation(InOutNode);
   }
   #endif
   ```

Call out the version bump in the PR description; it has to be sequenced with the other branches.

### Changing behavior

Changing a default, a value range, a pin, or what an existing option means changes the output of graphs that already exist.

- Prefer a new opt-in setting that defaults to the current behavior.
- If the current behavior is a bug, fix it, and describe in the PR exactly which graphs will produce different results.
- Don't tighten input validation "while you're there". Something that used to be accepted and now errors out is a behavior change too.

## Anatomy of a node

Most nodes are four pieces sharing one name. [`PCGExMovePivot`](Source/PCGExElementsSpatial/Public/Elements/PCGExMovePivot.h) is a small, complete example worth copying from.

| Piece | Name | Role |
|---|---|---|
| Settings | `UPCGEx<Name>Settings` | The reflected, user-facing properties. Declares the node with `PCGEX_NODE_INFOS(<Name>, "Title", "Tooltip")`. |
| Context | `FPCGEx<Name>Context` | Per-execution state. |
| Element | `FPCGEx<Name>Element` | `Boot` validates inputs and settings; `AdvanceWork` drives execution. |
| Processor | `PCGEx<Name>::FProcessor` | Per-dataset work: `Process` prepares, `ProcessPoints` runs in parallel. |

- Derive from the processor base that matches your data (points, paths, clusters) instead of starting from `UPCGSettings`; the base handles inputs, filters, batching and output staging.
- `Boot` is where a node refuses to run. Check attribute names and required inputs there and return `false` with a logged reason.
- The `.cpp` defines `LOCTEXT_NAMESPACE` and `PCGEX_NAMESPACE` at the top and undefines both at the bottom.
- Pick the title color from the existing set (`PCGEX_NODE_COLOR_NAME(...)`) to match the node's family.

User documentation lives on [GitBook](https://pcgex.gitbook.io/pcgex) and is maintained separately. If your PR adds a node or a user-visible option, describe it in the PR in enough detail for a doc page to be written from it.

## Commits and pull requests

- **One topic per PR.** A bug fix and an unrelated refactor are two PRs. Don't reformat code you aren't otherwise changing; it buries the actual diff.
- **Commit subjects** start with the area in brackets, followed by an imperative summary:
  ```
  [Collections] Guard smart culling against inverted distances
  [Paths] Add closed-loop support to Path Reduce
  ```
  Use the module's short name (`Core`, `Paths`, `Clusters`, `Sampling`, `Topology`, ...), or `Misc` when it spans several.
- **In the PR description**, state:
  - what the change does and why;
  - which engine version(s) and platform(s) you built and tested on;
  - any behavior change for existing graphs, and any redirect or version bump you added;
  - how to see it working (a minimal graph description is enough).
- **Tests.** Automation tests live in a separate plugin, [PCGExtendedToolkitTest](https://github.com/Nebukam/PCGExtendedToolkitTest). If your change alters behavior that a test covers, update the test alongside it; new tests for new behavior are very welcome.

## Checklist

- [ ] Forked from and targeting `main`
- [ ] Compiles for the editor
- [ ] A project packages without errors or warnings
- [ ] The plugin packages as a plugin
- [ ] `fab-preflight.py` and `pcgex-lint.py` exit clean
- [ ] Copyright notice on every new file; contribution line added to modified ones
- [ ] No new third-party code
- [ ] Reflected enums are prefixed `EPCGEx`
- [ ] No anonymous namespaces or file-scope `static` in `.cpp` files
- [ ] `WITH_EDITOR` guards match between declaration and definition
- [ ] Nothing loads synchronously, creates UObjects, or mutates shared state during processing
- [ ] Renames ship with redirects; changed settings ship with a migration
- [ ] Behavior changes for existing graphs are called out in the PR
