# SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
# SPDX-License-Identifier: MIT

# The NVIDIA driver releases this libmc revision is verified against.  A
# binary still runs only on the exact release it was compiled for; the set
# says which releases a build may target without MC_ALLOW_UNTESTED_DRIVER=1.
#
# The set is a window, not a history: when a release leaves it, delete the
# conftest probes (and their #if) that only it needed -- `make check-drivers`
# names the probes that read the same on every listed release.
#
# MC_NVIDIA_VERSION is the default build target and must stay in lockstep
# with the third_party/open-gpu-kernel-modules submodule gitlink.  Every other
# release is fetched by `make fetch-driver VER=<release>` into
# third_party/nvidia/<release>, at the upstream commit recorded here.
MC_NVIDIA_VERSION  := 610.43.02
MC_NVIDIA_VERIFIED := 610.43.02 615.71.09

MC_NVIDIA_COMMIT_610.43.02 := 57130a2702d565be81200ea2e114abcb0455e8bb
MC_NVIDIA_COMMIT_615.71.09 := 61dcc93722ecb418bb5f2e00923f05b4b8051dd1

# Source tree for a release: the submodule for the default, a fetched
# checkout for the rest.
mc_nvidia_src = $(if $(filter $(1),$(MC_NVIDIA_VERSION)),$(REPO_ROOT)/third_party/open-gpu-kernel-modules,$(REPO_ROOT)/third_party/nvidia/$(1))
