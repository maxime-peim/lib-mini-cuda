---
functions: cuStreamSetAttribute, cuStreamGetAttribute, cuStreamCopyAttributes
family: stream
status: parity
probe: stream/attr
also: stream/stream_states, stream/null_handles, stream/dead_handles, stream/stream_claims
sections: cuStreamSetAttribute, cuStreamGetAttribute, cuStreamCopyAttributes
hardware: any
---

# cuStreamAttributes

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/stream/cuStreamAttributes.md`.

## libmc design

A NULL context is libcuda's "no current context": a live stream names its own context and the call works, as libcuda's (`stream/stream_states`, `no_ctx`); the NULL stream names none, and the call is `MC_ECONTEXT`, as libcuda's `CUDA_ERROR_INVALID_CONTEXT` (`stream/null_handles`, `<fn>/no_ctx/null`). `mc_stream_copy_attributes` with a NULL context needs both streams live: a NULL stream on either side is `MC_ECONTEXT` (`cuStreamCopyAttributes/no_ctx/null_dst`, `null_src`); with a context, the NULL stream is the default stream and the copy succeeds (`ctx/null_dst`, `ctx/null_src`).

`mc_stream_set_attribute`, `mc_stream_get_attribute` and `mc_stream_copy_attributes` (`mc/stream/stream.c`) keep the
four attributes libcuda stores on a stream, in the stream record (`attrs`, slots from `mc__stream_attr_slot`,
`mc/stream/props.c`). No driver call, as libcuda's (`stream/attr`: every section made none).

- Priority: clamped as at creation (`mc__stream_clamp_priority`): set 1 reads back 0, -5 reads back -5. It is the
  stream's creation priority too (`cuStreamCreate.md`).
- Access policy window, synchronization policy and memory sync domain: stored and read back as set, as libcuda reads
  them back (`access_policy_readback`, `sync_policy_after_yield`, `mem_sync_domain_after_remote`, measured).
- `mc_stream_copy_attributes` copies the four slots from `src` to `dst`; the flags and the id are not copied, as the
  libcuda copy copies attributes only (`priority_on_copy`, measured for the priority). A NULL `src` is `MC_OK` and
  copies nothing, as libcuda's (`null_src`).
- Refused with `MC_EINVAL` (`CUDA_ERROR_INVALID_VALUE`): the launch-only cooperative attribute and an unknown ID
  (`cooperative`, `unknown_id`, measured).
- Consistent with the rest of libmc, a NULL value or NULL output is `MC_EINVAL`. libcuda crashes on those
  (SIGSEGV, research `probes/stream/attr_null.c`), so there is no libcuda result to match; that is recorded in
  Differences as a quirk.

No stream attribute changes the work a stream submits: none of the four is a launch field in the measured
submissions (libcuda-research `cards/stream/cuStreamAttributes.md`).

## Beyond libcuda

None.

## Differences

- intended `cuStreamGetAttribute/state/null_out` expects `CUDA_ERROR_INVALID_VALUE`: libcuda crashes (SIGSEGV) on a
  NULL output, one case per process (`stream/stream_states`); libmc returns `MC_EINVAL`, as for every NULL output.
- intended `cuStreamSetAttribute/state/null_out` expects `CUDA_ERROR_INVALID_VALUE`: the same for a NULL value
  (also measured by libcuda-research `probes/stream/attr_null.c`).
- intended `cuStreamGetAttribute/dead/` expects `not run`: a made-up or destroyed handle is a caller error in libmc
  (`mc_stream.h`, the user's decision of 2026-12-14); libcuda faults on each (`killed by SIGSEGV`,
  `stream/dead_handles`, one case per process), and the twin makes none of the calls.
- intended `cuStreamSetAttribute/dead/` expects `not run`: as `cuStreamGetAttribute/dead/`.
- intended `cuStreamCopyAttributes/dead/` expects `not run`: as `cuStreamGetAttribute/dead/`.
