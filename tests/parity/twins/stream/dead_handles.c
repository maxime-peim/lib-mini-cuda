/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * dead_handles.c — libmc's twin of libcuda-research's probes/stream/dead_handles.c: every
 * stream and event function given a made-up or destroyed handle.  libcuda faults on each
 * (killed by SIGSEGV, one case per process).  A dead handle is a caller error in libmc
 * (mc_stream.h, the user's decision of 2026-12-14): libmc does not detect it, so the twin
 * makes none of these calls.  Each label prints `not run`, which the cards hold.
 */

#include "parity.h"

int main(void) {
    PARITY_RESULT("cuStreamQuery/dead/bogus", "not run");
    PARITY_RESULT("cuStreamQuery/dead/destroyed", "not run");
    PARITY_RESULT("cuStreamSynchronize/dead/bogus", "not run");
    PARITY_RESULT("cuStreamSynchronize/dead/destroyed", "not run");
    PARITY_RESULT("cuStreamWaitEvent/dead/bogus", "not run");
    PARITY_RESULT("cuStreamWaitEvent/dead/destroyed", "not run");
    PARITY_RESULT("cuStreamAddCallback/dead/bogus", "not run");
    PARITY_RESULT("cuStreamAddCallback/dead/destroyed", "not run");
    PARITY_RESULT("cuLaunchHostFunc/dead/bogus", "not run");
    PARITY_RESULT("cuLaunchHostFunc/dead/destroyed", "not run");
    PARITY_RESULT("cuStreamAttachMemAsync/dead/bogus", "not run");
    PARITY_RESULT("cuStreamAttachMemAsync/dead/destroyed", "not run");
    PARITY_RESULT("cuStreamWaitValue32/dead/bogus", "not run");
    PARITY_RESULT("cuStreamWaitValue32/dead/destroyed", "not run");
    PARITY_RESULT("cuStreamWriteValue32/dead/bogus", "not run");
    PARITY_RESULT("cuStreamWriteValue32/dead/destroyed", "not run");
    PARITY_RESULT("cuStreamBatchMemOp/dead/bogus", "not run");
    PARITY_RESULT("cuStreamBatchMemOp/dead/destroyed", "not run");
    PARITY_RESULT("cuStreamGetFlags/dead/bogus", "not run");
    PARITY_RESULT("cuStreamGetFlags/dead/destroyed", "not run");
    PARITY_RESULT("cuStreamGetPriority/dead/bogus", "not run");
    PARITY_RESULT("cuStreamGetPriority/dead/destroyed", "not run");
    PARITY_RESULT("cuStreamGetId/dead/bogus", "not run");
    PARITY_RESULT("cuStreamGetId/dead/destroyed", "not run");
    PARITY_RESULT("cuStreamGetDevice/dead/bogus", "not run");
    PARITY_RESULT("cuStreamGetDevice/dead/destroyed", "not run");
    PARITY_RESULT("cuStreamGetCtx/dead/bogus", "not run");
    PARITY_RESULT("cuStreamGetCtx/dead/destroyed", "not run");
    PARITY_RESULT("cuStreamGetAttribute/dead/bogus", "not run");
    PARITY_RESULT("cuStreamGetAttribute/dead/destroyed", "not run");
    PARITY_RESULT("cuStreamSetAttribute/dead/bogus", "not run");
    PARITY_RESULT("cuStreamSetAttribute/dead/destroyed", "not run");
    PARITY_RESULT("cuStreamCopyAttributes/dead/bogus_dst", "not run");
    PARITY_RESULT("cuStreamCopyAttributes/dead/destroyed_dst", "not run");
    PARITY_RESULT("cuStreamCopyAttributes/dead/bogus_src", "not run");
    PARITY_RESULT("cuStreamCopyAttributes/dead/destroyed_src", "not run");
    PARITY_RESULT("cuStreamDestroy/dead/bogus", "not run");
    PARITY_RESULT("cuStreamDestroy/dead/destroyed", "not run");
    PARITY_RESULT("cuEventRecord/dead/bogus", "not run");
    PARITY_RESULT("cuEventRecord/dead/destroyed", "not run");
    PARITY_RESULT("cuEventRecordWithFlags/dead/bogus", "not run");
    PARITY_RESULT("cuEventRecordWithFlags/dead/destroyed", "not run");
    PARITY_RESULT("cuEventRecord/dead/bogus_event", "not run");
    PARITY_RESULT("cuEventRecord/dead/destroyed_event", "not run");
    PARITY_RESULT("cuEventRecordWithFlags/dead/bogus_event", "not run");
    PARITY_RESULT("cuEventRecordWithFlags/dead/destroyed_event", "not run");
    PARITY_RESULT("cuStreamWaitEvent/dead/bogus_event", "not run");
    PARITY_RESULT("cuStreamWaitEvent/dead/destroyed_event", "not run");
    PARITY_RESULT("cuEventQuery/dead/bogus", "not run");
    PARITY_RESULT("cuEventQuery/dead/destroyed", "not run");
    PARITY_RESULT("cuEventSynchronize/dead/bogus", "not run");
    PARITY_RESULT("cuEventSynchronize/dead/destroyed", "not run");
    PARITY_RESULT("cuEventElapsedTime/dead/bogus_start", "not run");
    PARITY_RESULT("cuEventElapsedTime/dead/destroyed_start", "not run");
    PARITY_RESULT("cuEventElapsedTime/dead/bogus_end", "not run");
    PARITY_RESULT("cuEventElapsedTime/dead/destroyed_end", "not run");
    PARITY_RESULT("cuEventDestroy/dead/bogus", "not run");
    PARITY_RESULT("cuEventDestroy/dead/destroyed", "not run");
    return 0;
}
