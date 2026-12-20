# Read-only native option discovery proof

Separate branch of the verified progressive base efb4c629. No existing
controller, grammar, UI, transaction, build or demo was changed. The
new files are not included in the running product.

## Native integration contract

1. On the owning Qt thread call **ReadActiveLocalOptionSnapshot(tabs)**.
   It reads the actual tab/TAS identity, map, selected run, revisions,
   SearchController setting maps and ordered modifier rows. It reports
   replay loading/loaded state, simulation cursor (only if loaded),
   horizon and search-running context separately. It does not construct
   a new configuration model or call a setter. For model consumers and
   headless fixtures use **ReadLocalOptionsFromModel(config, context)**.
2. Build a typed **LocalOptionQuery** from an already interpreted
   request: explicit Strategy, Target or one ModifierPass. A pass can
   be pinned by the caller's observed current row, its native
   type ID/exact native display label, or configured input-access
   predicate using the engine registry. These are intersected if given.
   A lonely unqualified pass is resolvable; several candidates yield
   their bounded visible choices, not a bulk query or an invented
   selected row. Configured Writer metadata is independent of the
   pass's disabled flag; unknown metadata refuses the effect query.
3. **DiscoverLocalOptions(snapshot, query)** returns typed Ok, Missing,
   Ambiguous, Stale, Invalid, or Unavailable. For example, “the end of
   this search pass's window” is a typed WindowEnd on a bound pass
   owner, not a text match against the overall simulation horizon.
   Named keys may match exact key or the real normalized native label;
   disambiguate duplicated labels, don't search other owners. Pin the
   returned scope for follow-up: tab/TAS/map, setup/base revisions and
   selected run. The stable option reference also includes the role,
   native type ID, explicit ordinal for a pass and native option key.
4. A future adapter can answer read-only directly or show one small
   chooser from the actual candidate set. Reread live scope at that
   time; no reason to parse again from guesses or silently change
   a stale reference. Cursor position does not change option identity,
   while a changed run or edit/revert does. Do not feed this result to
   a generic setter. A future write needs its own native validation,
   review/transaction rules and unchanged-scope check.

Option rows come from registered keys, native labels, declared defaults
and actual configured values. Native time policy is included when that
component has a max window. Boolean and known unit/time roles are
reported for the small explicit set understood here; other tokens stay
native scalar rather than inventing a setting schema. Scripts, shapes,
paths, other opaque or non-scalar values are not echoed. Configuration
can still be read without a loaded run. It is not a declaration that all
registered fields are visible/enabled under current QML choices, that
a current job uses them, or that a new search would validate.

### Timing example

If a pass stores 4.320 s as maximum and is set to **search horizon**
with a 9.650 s simulation horizon, the existing native helper resolves
9.640 s in **user input time**, then projects the 9.650 s simulation
time of that last possible input. The equivalent target resolves
9.650 s in **simulation time** directly, without a second 10 ms shift.
A fixed 9.820 s input maximum retains that raw value and reports a
separate projected clamp at the horizon. Duration parameters such as
Smooth steering's Radius are not absolute window ticks. A missing
horizon or invalid mode yields an explicit unresolved window; no
substitution of viewer cursor time. Window projections are not proof
that the full configuration or scheduling is valid. Chain flags are
reported as edit context, not a promise about what else would change.

## Verified and not verified

The standalone test runner compiled the active-tab getter adapter and
ran **66 headless native checks** using the real SearchConfigurationModel,
SetupStore, registered components/options and timeline helpers. The
tests cover two identical effect-matching modifiers (including a
disabled one), ambiguity, explicit row/type matching, unknown metadata,
Gas vs Brake, stored vs projected clocks, linked state, absent loaded
context, stale tab and run, setup edit/revert, withheld scripts and an
unchanged native store on every query. It did not instantiate or mutate
a graphical TabManager, drive voice recognition, or certify an actual
guided scenario. No current product coverage claim follows from this
proof.

Using the already built matching progressive app's native/core archives
and installed Qt SDK, from this isolated checkout:

    OPTION_TEST_CPU=2 tools/check_local_option_discovery.sh \
      /path/to/efb4c62/app/build /path/to/Qt \
      /path/to/pinned/Validator /path/to/isolated/scratch

This compiles only the getter wrapper and test probe, with no GUI,
microphone, network, GPU or full application build.
