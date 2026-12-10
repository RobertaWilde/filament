# Filament Release Notes log

**If you are merging a PR into main**: please add the release note below, under the *Release notes

**If you are cherry-picking a commit into an rc/ branch**: add the release note under the
appropriate header in [RELEASE_NOTES.md](./RELEASE_NOTES.md).

## Release notes for next branch cut
- engine: add a bounded `MaterialParameterValidator` for material uniform parameters; invalid types, missing parameters/values, out-of-range values, and non-finite floats are rejected before updating the UBO, with diagnostic logs and thread-safe write serialization.
