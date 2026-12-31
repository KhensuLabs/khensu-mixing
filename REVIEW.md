# Review instructions

Failure in this repository means a user's audio or session is damaged or lost,
or the app states a measurement or gives mixing advice that is wrong. Either one
is always Important, even when the code path is rare.

- A claim about behaviour needs a file and a line as evidence. A claim about
  sound or loudness needs a number, not an opinion.
- If a bug is part of a pattern, say so and list the other places, so every case
  gets fixed.
- When a render path changes, check that it reads `renderInputPath()`, writes to
  `uniqueRenderFile()` and cannot overwrite its source.
- When a stored measurement or cached result changes meaning, check that its
  version was bumped. An old cached value shown as current is wrong advice.
- When a threshold, target or golden fingerprint changes, ask for the corpus
  numbers behind it.
- When background work changes, check what happens if the user switches session
  or closes the app before it finishes. In the plug-in, check that the audio
  thread never allocates, locks or waits.
- Skip generated files, lockfiles, and anything `scripts/check_doc_drift.py`,
  `scripts/agent_rules.py` or ruff already checks.
- Style and naming are a Nit. Report five of those at most.
- When reviewing a change again, look only at what is new since the last review.
