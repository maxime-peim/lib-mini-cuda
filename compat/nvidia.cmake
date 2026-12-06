# SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
# SPDX-License-Identifier: MIT

# The NVIDIA driver releases this libmc revision is verified against.  A
# binary still runs only on the exact release it was compiled for; the set
# says which releases a build may target without MC_ALLOW_UNTESTED_DRIVER.
#
# The set is a window, not a history: when a release leaves it, delete the
# conftest probes (and their #if) that only it needed -- the check-drivers
# target names the probes that read the same on every listed release.
#
# MC_NVIDIA_VERSION is the default build target and must stay in lockstep
# with the third_party/open-gpu-kernel-modules submodule gitlink.  Every other
# release is fetched by `cmake -DVER=<release> -P cmake/fetch_driver.cmake`
# into third_party/nvidia/<release>, at the upstream commit recorded here.
set(MC_NVIDIA_VERSION 610.43.02)
set(MC_NVIDIA_VERIFIED
  595.44.02
  595.44.03
  595.44.05
  595.44.06
  595.44.07
  595.44.08
  595.44.09
  595.44.10
  595.44.11
  595.44.13
  595.44.14
  595.44.15
  595.44.16
  595.45.04
  595.58.03
  595.71.05
  595.80
  595.84
  595.91.07
  595.99.02
  595.104.02
  595.112.07
  595.112.13
  610.43.02
  610.43.03
  610.57.04
  615.71.09
  615.71.10
  615.78.08
  620.70.06
  620.70.10
  620.73.04
  620.85.02
)

set(MC_NVIDIA_COMMIT_595.44.02 2c7bfb47060233bda7c37c8065c0ddcac0d3da05)
set(MC_NVIDIA_COMMIT_595.44.03 667aaff65496516c019bd2578bd9c4f43790c980)
set(MC_NVIDIA_COMMIT_595.44.05 b04fce9aeb98acf128c86ce26400bd2e88af67d3)
set(MC_NVIDIA_COMMIT_595.44.06 07dedd6f18daa84d4df599ee09ae0c171a374272)
set(MC_NVIDIA_COMMIT_595.44.07 93a026bd99657d8fcef39f4015bdccbdad9534dc)
set(MC_NVIDIA_COMMIT_595.44.08 5699df640163d08794eeef1c36c68fcc0f15a9b1)
set(MC_NVIDIA_COMMIT_595.44.09 ad7cd7ebde489c306b6fa6c68c16fdb5bc089312)
set(MC_NVIDIA_COMMIT_595.44.10 d8703d12a14d9c6d6936ea2ae750a07796c52e7f)
set(MC_NVIDIA_COMMIT_595.44.11 6ccc5609b5ce3d7b8734eece377705c238aa4dcd)
set(MC_NVIDIA_COMMIT_595.44.13 df2cfdc057a4e13e9f8da55d688aefd932eb0d1b)
set(MC_NVIDIA_COMMIT_595.44.14 95160c543951de2f6a229ebe7c559438bbebf7b5)
set(MC_NVIDIA_COMMIT_595.44.15 f661a59d7ba8f694b0436234c3e796056b4f9b94)
set(MC_NVIDIA_COMMIT_595.44.16 61517b147d5f09ab0658c96b492fc8634b1a5ca5)
set(MC_NVIDIA_COMMIT_595.45.04 df1c9a3de2be4b130f4fc7680f7198193d8ac6ad)
set(MC_NVIDIA_COMMIT_595.58.03 db0c4e65c8e34c678d745ddb1317f53f90d1072b)
set(MC_NVIDIA_COMMIT_595.71.05 51edebee79919b54f498c19a0be31982cd97646e)
set(MC_NVIDIA_COMMIT_595.80 5be0ed832e155d862d5d81e6983b2861b6c980f7)
set(MC_NVIDIA_COMMIT_595.84 722ae84526a09ed672fbe75448e2909834ba4cce)
set(MC_NVIDIA_COMMIT_595.91.07 9f087a6d4e86d85acc0ce1d354d6276fe5047b29)
set(MC_NVIDIA_COMMIT_595.99.02 e394a404108a9ce5bba988c1dddf694dabbd4a43)
set(MC_NVIDIA_COMMIT_595.104.02 ac24e02fc090c3e05c1fc03384b317ac2cc301b5)
set(MC_NVIDIA_COMMIT_595.112.07 d8257d95ae5fed364163e4df51db66df8b1ee0d2)
set(MC_NVIDIA_COMMIT_595.112.13 8c8e0a62b6b8825daf8afb3a2860ca33c2061793)
set(MC_NVIDIA_COMMIT_610.43.02 57130a2702d565be81200ea2e114abcb0455e8bb)
set(MC_NVIDIA_COMMIT_610.43.03 452cec62d827034798072827d3866d1881662b77)
set(MC_NVIDIA_COMMIT_610.57.04 e4a5faa2567f28c8eabe0ebb6422b6d0abcf37eb)
set(MC_NVIDIA_COMMIT_615.71.09 61dcc93722ecb418bb5f2e00923f05b4b8051dd1)
set(MC_NVIDIA_COMMIT_615.71.10 6f3be8c9c3fb4ed6ffc607a0d32d31ce4db7fba5)
set(MC_NVIDIA_COMMIT_615.78.08 1a82fbfda8f321b056eb3568850f9316c5e465c5)
set(MC_NVIDIA_COMMIT_620.70.06 e6a2e01579fbbd1ca2ed43fef2ee2589e9bd8bd9)
set(MC_NVIDIA_COMMIT_620.70.10 794d19b17afe4a1fedd59e5ef358ffb2dec826bf)
set(MC_NVIDIA_COMMIT_620.73.04 a4b95f6a2db0bba10ccaccef79190a3c18dcf14a)
set(MC_NVIDIA_COMMIT_620.85.02 f6913565e860631c94879f463d0f3e0a7e7da9e2)

# Sets out to the source tree of a release: the submodule for the default, a
# fetched checkout for the rest.
function(mc_nvidia_src version root out)
  if(version STREQUAL MC_NVIDIA_VERSION)
    set(${out} "${root}/third_party/open-gpu-kernel-modules" PARENT_SCOPE)
  else()
    set(${out} "${root}/third_party/nvidia/${version}" PARENT_SCOPE)
  endif()
endfunction()
