---
functions: cuDriverGetVersion
family: init
status: designed
probe: init/device_query
sections: cuDriverGetVersion/
hardware: any
---

# cuDriverGetVersion

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/init/cuDriverGetVersion.md`.

## libmc design

`mc` reports the release it was built for (`MC_NVIDIA_VERIFIED`, see the
libmc CLAUDE.md). It checks the loaded driver at init and returns
`MC_EVERSION` on a mismatch. No new entry point is needed.

## Beyond libcuda

- done `tests/unit/mc_rm_version_test.c:test_mismatch`: The check at init is
  stronger than a version number: libcuda does not verify the loaded module
  at all.
