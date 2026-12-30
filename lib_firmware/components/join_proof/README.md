# join_proof

The V1 join proof (D-097), normative in `docs/14-wire-format.md` § *V1 join proof — frozen*, with
vector class 16, `schema/testvectors/join_proof_v1.json`.

- **Bodies.** `JOIN_PROOF` and `PEER_CONFIRMED` (120 bytes) and `JOIN_ACCEPTED` (188), each the
  whole `CtlEnvelope.body` of `msg_type 10 JOIN`, tagged with HMAC-SHA256 under the frozen
  `join_proof(sender, receiver)` key of the edge's pair root (`pair_keys`).
- **`JoinVerifier`**, A's or B's. It checks a body in docs/14's order, each refusal a
  `CommandResult` status and detail; promotes a pending member atomically, A making the proof's
  revision active; and answers `JOIN_ACCEPTED` (A, with the broadcast key) or `PEER_CONFIRMED`
  (B, which holds no broadcast key). A repeated proof gets the same answer byte for byte.
  `reboot()` applies A's rule that a pending member does not survive a boot.
- **`JoinProver`**, C's. It builds the proof and gives each answer its verdict: accept, ignore,
  or out of sync for a Hub of another dictionary.

Every tag and echoed field is compared in constant time. Neither role takes or holds
`project_admin_key` or `device_management_root`.

Not here, because the documents leave it open (D-097's gaps, the owner's to decide): what an
active member's re-join is checked against beyond its staged transaction and revision, when C
retries a proof, and what B's pending peer does across B's reboot. Carrying a body over `ctl`,
and persisting a promotion, are the caller's. No firmware application uses this component yet.

`test/join_proof_vector_test.cpp` runs the whole vector file: both edges' keys, the four bodies
byte for byte, every scenario step for A's verifier and B's with the state after each, and C's
verdict on each answer.
