# Typed, read-only Passes selection

This isolated planner does not change a pass, select a UI row, interpret
speech, or run a search. It is an input to a future app-owned transaction,
not an authority to execute one. The baseline uses the native
SearchConfigurationModel, SetupStore, and registered modifier metadata from
efb4c6295b4a59b2138272552c990d1e46bd31fd. No app build or UI integration
is needed to exercise the planner.

## What a selection means

A typed request must explicitly select all matches or give one inclusive
1-based range. An optional capability filter uses the registry's *configured*
read/write predicate for Steering, digital Accelerate, digital Brake, or
analog Gas, not the modifier label or incidental execution behavior. A
disabled pass can still be a configured match; the receipt reports its actual
enabled flag. Missing or invalid capability metadata blocks selection. The
planner cannot say what a script really mutates at runtime from undeclared
metadata.

One row may have the same registered type and display label as another. Row
identity is therefore its original setup ordinal **inside the exact scoped
native list**, together with its registered type, not the label or an ID
assumed to survive reordering. `LocalPassOrdinalDomain` distinguishes:

| Domain | Numbered against |
| --- | --- |
| `SetupOrder` | All native Passes rows, including disabled ones |
| `CapabilityOrder` | All configured matches before a range or exclusions |
| `DropdownOrder` | Real entries in a caller-supplied, bound pass dropdown model |
| `IncludedOrder` | The initial selected subset, in setup order, before exclusions |

`IncludedOrder` is only meaningful for exclusions. The dropdown mapping
comes from the owner of the actual dropdown model, omits non-pass entries,
and validates its exact backing setup and each selected identity. It is not a
viewport position, exposed widget index, coordinate, or guessed mapping.
The worktree does not connect a view to this input. An unbound request for
dropdown order fails; it cannot fall back to the full setup.

For a concrete setup where rows 1, 3 and 5 write Brake, "all Brake writers
except the first matching writer" prepares rows 3 and 5. "Matching writers
2 through 3, except the first of that selection" prepares only row 5.
"Except the first" without a known domain asks which order the user means
and has no prepared effect. An exclusion outside the original selected
set or its claimed ordinal domain is an error, not a silently dropped
filter. All exclusions use fixed pre-exclusion snapshots; overlap never
renumbers later exclusions. An empty set prepares nothing.

## Reading and revalidating

1. Hold the active tab on its owning Qt thread and use
   `ReadActiveLocalPassSnapshot` to obtain actual ordered setup values.
   The scope binds tab, TAS, map, selected run, setup revision, search serial
   and base edit revision. Append an exact dropdown model only when the
   request has that UI context.
2. Build the typed `LocalPassSubsetQuery`, pin the known original scope,
   and call `PlanLocalPassSubset`. An ambiguous or otherwise invalid
   answer has no prepared targets. Successful output is an ordered typed
   receipt with exact target rows, registered kinds, labels and current
   flags. Three tokens bind the full ordered native setup, the optional
   dropdown order and the original selector. Pass settings, remembered
   configuration and chain data affect the setup token but are not returned
   in the receipt. Treat it as short-lived app state, not an external
   autocommand or a permanent identity.
3. Before any future operation, recapture real owner-thread state and
   call `RevalidateLocalPassSubset` on the same query. It replans and
   requires the exact original receipt. Setup edit-then-revert, stale
   run/tab, changed mapping, same-kind row edits, or a changed selector
   cannot silently retarget. A future host still owns user intent,
   previews, undo, and one atomic action: do not update per-row without
   keeping the operation scoped and intact. Nothing in this slice acts
   on a pass flag, settings, time window, or input editor.

The planner bounds a snapshot to 1024 rows and limits requests to 64
exclusions. Unsupported native value types, malformed or excessive snapshots
fail closed. It does not interpret opaque native metadata or count these
proofs as delivered app-wide voice coverage.

## Standalone verification

Run against the existing matching app build libraries, a Qt development
tree, and validator source used by that build. Generated files go to a new
scratch path. PASS_TEST_CPU selects one allowed core (default 2).

    tools/check_local_pass_subset.sh APP_BUILD QT_ROOT VALIDATOR_SOURCE SCRATCH_OUTPUT

The runner compiles the TabManager adapter and probes the real headless
SearchConfigurationModel/SetupStore using native registered modifiers.
Tests cover distinct Brake and Gas intent, read and write predicates,
duplicate types, disabled matches, all four order domains, no-op/empty or
ambiguous/invalid selectors, bounded chooser binding, stale state and no
setup edits. A small synthetic chooser mapping verifies the model contract;
this is not a graphical dropdown or ASR test.
