## 1. Semantic Change Description

- **Affected Subsystem & Layer**: <!-- e.g. L3 src/net (streaming-proxy-core) or L1A src/pipeline (protocol-bridge) -->
- **Related Issue**: <!-- e.g. Closes #1 -->
- **Trigger & Runtime Path**: <!-- startup / SIGHUP reload / per-request / per-SSE-chunk -->
- **Observable Before -> After Behavior**:
  - **Before**:
  - **After**:
- **Failure & Compatibility Behavior (`fail_closed` / SSE framing / memory wipe)**:

## 2. Break-It-On-Purpose (Red-Green Ablation) Evidence

> Mandatory: Temporarily break or revert the core invariant guarded by your tests and paste the real behavioral `FAIL` output below (compile errors do not count).

- **Intentional Mutation Applied**:
- **Captured `FAIL` (RED) Output**:
  ```text
  ```

## 3. Executed Checks & Raw Output

- [ ] `bash tests/guards/ablation_verify.sh`
- [ ] `cmake -S . -B build-guards -DLEXWEIR_GUARDS_ONLY=ON && cmake --build build-guards && ctest --test-dir build-guards --output-on-failure`
- [ ] Subsystem unit / fuzz tests

```text
Paste summary output here
```

## 4. Explicitly Unverified Paths / Environments (Never Leave Blank)

- **Not Run in This PR**: <!-- e.g. Not tested on Windows MSVC; or tested against deterministic Mock SSE server only, live Gemini Web sidecar not run -->

## 5. Maintainer Stop-Line & Doc Sync Checklist

- [ ] Owning `docs/subsystems/*.md` contract updated in this PR (or N/A for pure internal refactor preserving behavior).
- [ ] PR links `Closes #<num>` so the GitHub Issue closes cleanly on merge (zero proposal docs committed under `docs/rfcs/`).
- [ ] **Maintainer Review Flag**: Does this PR touch `vcpkg.json`, `CMakeLists.txt` flags, `.github/workflows/`, or `tests/guards/` budgets? (`Yes — Hold for Maintainer` / `No`)
