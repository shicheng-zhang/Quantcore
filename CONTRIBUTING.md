# Contributing

Contributions are welcome. QuantCore is maintained as a community-driven
portfolio piece and educational tool under the MIT License.

Please:

- Keep server-side code in C11 under `src/` and `include/`. Keep browser code
  in HTML, CSS, and JS under `web/static/`.
- Keep changes modular; prefer extending existing modules over editing
  unrelated ones.
- Write clear commit messages.
- Add C tests under `tests/`, and run `make test` before submitting.
- Run `bash scripts/verify_stability.sh` for the full stability gate.
- Update documentation for user-visible changes.
- Be honest about what is real versus simulated — do not relabel a simulation
  as live data, or a heuristic as a learned model.

## Ground rules

- No real capital, no live-broker defaults. Paper-only.
- No credential persistence in the working tree.
- Runtime artifacts belong under `data/`, not in source control.
- The legacy `python/`, `cpp/`, and `nexus/` trees are reference only. Do not
  add new runtime code there.
