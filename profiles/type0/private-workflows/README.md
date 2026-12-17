# Private-repo workflows

These files are templates for your PRIVATE repository. Do not put them in the public framework repo.

## Compile benchmark (`type0-compile-bench.yml`)
1. Create a private repo. Create a release with tag `inputs` and attach `EBOOT.BIN` (the file extracted from your ISO) as an asset.
2. Copy `type0-compile-bench.yml` to `.github/workflows/` in that private repo.
3. Actions, then "Type-0 ARM64 compile benchmark", then Run workflow. Defaults compile 6 units per shard on 8 shards (48 units).
4. Read the summary at the bottom of the run page. Only a timing CSV is uploaded.

Cost: the default run uses about 8 runner jobs of roughly 15 to 25 minutes each (an estimate, not measured on GitHub). Private repos have a monthly free-minutes quota; check yours.
