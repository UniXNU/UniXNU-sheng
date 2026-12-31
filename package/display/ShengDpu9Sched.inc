// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included inside the staged 26C5035r NativeLegacyDisplay class.
// Single-owner deadline-aware display scheduler, strict cursorRunGen barrier,
// pre-MMIO atomic direct-splice claim, and bounded post-latch cursor drain.
#if defined(NATIVE_LEGACY_MACOS) && NATIVE_LEGACY_MACOS && \
    (defined(__IOKIT_IOWORKLOOP_H) || defined(SHENG_DPU9_QUEUE_HOST_TEST))
#define SHENG_DPU9_SCHED_MACOS_QUEUE 1
#else
#define SHENG_DPU9_SCHED_MACOS_QUEUE 0
#endif
#if defined(KERNEL) && defined(NATIVE_LEGACY_MACOS) && NATIVE_LEGACY_MACOS && \
    !SHENG_DPU9_SCHED_MACOS_QUEUE
#error "SHENG_DPU9_SCHED_MACOS_QUEUE must be 1 on macOS kernel builds"
#endif

    struct ShengRetireGuard {
        MultiLayerState *state;
        bool active;
        explicit ShengRetireGuard(MultiLayerState *m)
            : state(m), active(m && m->schedEnabled) {
            if (active) ++state->retireDepth;
        }
        ~ShengRetireGuard() {
            if (active && state->retireDepth) --state->retireDepth;
        }
        ShengRetireGuard(const ShengRetireGuard &) = delete;
        ShengRetireGuard &operator=(const ShengRetireGuard &) = delete;
    };

#if SHENG_DPU9_SCHED_MACOS_QUEUE
    static inline unsigned char *shengNextCell(const OriginalLegacySwapRequest *r) {
        return reinterpret_cast<unsigned char *>(const_cast<OriginalLegacySwapRequest *>(r)) + kRequestNext;
    }
    static inline unsigned char *shengPrevCell(const OriginalLegacySwapRequest *r) {
        return shengNextCell(r) + 8;
    }
#endif
    static inline const void *shengReadPtr(const void *cell) {
        const void *p = nullptr;
        memcpy(&p, cell, sizeof(p));
        return p;
    }
    static inline void shengWritePtr(void *cell, const void *p) {
        memcpy(cell, &p, sizeof(p));
    }

    bool shengSchedEnabled() const {
        return ml && ml->schedEnabled;
    }

    unsigned mlPlanCap() const {
        return (ml && ml->schedEnabled) ? MultiLayerState::kPlanSlots : 32u;
    }

    bool shengOnWorkLoopGate() const {
#if defined(__IOKIT_IOWORKLOOP_H)
        IOWorkLoop *loop = getWorkLoop();
        return loop != nullptr && loop->inGate();
#elif defined(SHENG_DPU9_QUEUE_HOST_TEST)
        return hostInGate;
#else
        return true;
#endif
    }

    bool mlIsSuperseded(const OriginalLegacySwapRequest *request) const {
        if (!ml || !ml->schedEnabled || !request) return false;
        const IOInterruptState st = mlLock();
        bool sup = false;
        const unsigned cap = mlPlanCap();
        for (unsigned i = 0; i < cap; ++i) {
            if (ml->plans[i].valid && ml->plans[i].request == request) {
                sup = ml->plans[i].cursorSuperseded;
                break;
            }
        }
        mlUnlock(st);
        return sup;
    }

    // True when a tracked untimed mixed swap carries an active cursor update strictly older
    // than cursorSeqWatermark that kickOnceMultiLayer() strips at submission.
    bool shengStaleMixedCursorLocked(const ValidatedPlan &p, uint64_t cursorSeqWatermark) const {
#if SHENG_DPU9_SCHED_MACOS_QUEUE
        if (!ml || !shengSchedEnabled() || !p.valid || !p.tracked || !p.seq || p.timedRequest) return false;
        if (!cursorSeqWatermark || p.seq >= cursorSeqWatermark) return false;
        const unsigned curIdx = ml->cursorIndex();
        if (!p.layers[curIdx].updated || !p.layers[curIdx].active) return false;
        if (p.bgUpdated || p.blank) return true;
        for (unsigned l = 0; l < native_dpu::kMaxLayers; ++l) {
            if (l != curIdx && p.layers[l].updated) return true;
        }
#else
        (void)p; (void)cursorSeqWatermark;
#endif
        return false;
    }

    void shengBreakCursorRunLocked(bool breakActiveEpoch = true) {
        if (!ml) return;
        if (ml->lastCursorRunGen) sheng_sched::add(sheng_sched::BarrierBreaks);
        ++ml->nextCursorRunGen;
        if (!ml->nextCursorRunGen) ml->nextCursorRunGen = 1;
        ml->lastCursorRunGen = 0;
        if (breakActiveEpoch) {
            ++ml->nextCursorActiveEpoch;
            if (!ml->nextCursorActiveEpoch) ml->nextCursorActiveEpoch = 1;
            ml->lastCursorActiveEpoch = 0;
        }
    }

    // Count what a content swap changes against the state validated before it, so a capture can
    // tell a repeated background write or layer-off update from a real one.
    void shengCountContentLocked(const ValidatedPlan &p) const {
        const unsigned idx = ml->cursorIndex();
        bool off = false, offReal = false, content = p.bgUpdated || !p.layers[idx].updated;
        for (unsigned l = 0; l < native_dpu::kMaxLayers; ++l) {
            if (l == idx || !p.layers[l].updated) continue;
            content = true;
            if (p.layers[l].active) continue;
            off = true;
            offReal |= ml->valLayerState[l].active;
        }
        if (!content) return;
        sheng_sched::add(sheng_sched::ContentSwaps);
        if (p.bgUpdated)
            sheng_sched::add(p.background == ml->valBackground ? sheng_sched::BgSame : sheng_sched::BgChange);
        if (off) sheng_sched::add(offReal ? sheng_sched::OffReal : sheng_sched::OffNoop);
        if (p.timedRequest) sheng_sched::add(sheng_sched::TimedContent);
    }

    // Assign immutable validation-order cursorRunGen and cursorActiveEpoch under planLock.
    // Hard barriers (blank, rejected/adopted, and any swap that writes the cursor plane other
    // than as an untimed pure move: hide, show-after-hide, mixed, timed, or a move that also
    // writes the background) break both cursorRunGen and cursorActiveEpoch. Pure active cursor
    // image/size changes while valCursorActive is already true break cursorRunGen but keep
    // cursorActiveEpoch so newer untimed active pure-cursor swaps can supersede stale older
    // cursor swaps across shape transitions without LIFO backward jumps or old-icon flashes.
    // Every other swap leaves the cursor plane alone and preserves both, whatever else it
    // carries: background writes, content layers switched off, or no update at all.
    void shengAssignCursorRunLocked(ValidatedPlan &stored) {
        stored.cursorRunGen = 0;
        stored.cursorActiveEpoch = 0;
        stored.cursorPositionCandidate = false;
        stored.cursorSuperseded = false;
        if (ml && stored.tracked && stored.seq) shengCountContentLocked(stored);
        if (!ml || !stored.tracked || !stored.seq || stored.blank) {
            shengBreakCursorRunLocked(true);
            return;
        }
        const unsigned idx = ml->cursorIndex();
        unsigned mask = 0;
        for (unsigned l = 0; l < native_dpu::kMaxLayers; ++l)
            if (stored.layers[l].updated) mask |= (1u << l);
        if (!(mask & (1u << idx))) return;
        const auto &c = stored.layers[idx];
        uint64_t requested = 0;
#if defined(NATIVE_LEGACY_MACOS) && NATIVE_LEGACY_MACOS
        if (stored.request) {
            memcpy(&requested, reinterpret_cast<const unsigned char *>(stored.request) + kRequestSwapInfoA, sizeof(requested));
        }
#endif
        const bool pureCursorShape =
            mask == (1u << idx) && !stored.bgUpdated && c.active && !c.video.enabled() && !c.ubwc.active &&
            !c.geom.scaled() && c.geom.dw > 0u && c.geom.dh > 0u &&
            c.geom.dw <= 256u && c.geom.dh <= 256u &&
            c.surface != nullptr && stored.cursorMemory != nullptr &&
            requested == 0;
        if (!pureCursorShape) {
            shengBreakCursorRunLocked(true);
            return;
        }
        const bool sameAsPrevVal =
            ml->valCursorActive &&
            ml->valCursorSurface == c.surface &&
            ml->valCursorMemory == stored.cursorMemory &&
            ml->valCursorFormat == c.format &&
            ml->valCursorStride == c.stride &&
            ml->valCursorTransfer == c.transfer &&
            ml->valCursorGeom.sx == c.geom.sx &&
            ml->valCursorGeom.sy == c.geom.sy &&
            ml->valCursorGeom.sw == c.geom.sw &&
            ml->valCursorGeom.sh == c.geom.sh &&
            ml->valCursorGeom.dw == c.geom.dw &&
            ml->valCursorGeom.dh == c.geom.dh;
        if (!sameAsPrevVal) {
            if (!ml->valCursorActive) {
                // Hide->show transition: non-supersedable hard barrier, opens fresh epoch + run.
                shengBreakCursorRunLocked(true);
                ++ml->nextCursorRunGen;
                if (!ml->nextCursorRunGen) ml->nextCursorRunGen = 1;
                ml->lastCursorRunGen = ml->nextCursorRunGen;
                ++ml->nextCursorActiveEpoch;
                if (!ml->nextCursorActiveEpoch) ml->nextCursorActiveEpoch = 1;
                ml->lastCursorActiveEpoch = ml->nextCursorActiveEpoch;
                return;
            }
            // Active cursor image/size/format change: break cursorRunGen, preserve cursorActiveEpoch.
            shengBreakCursorRunLocked(false);
            ++ml->nextCursorRunGen;
            if (!ml->nextCursorRunGen) ml->nextCursorRunGen = 1;
            ml->lastCursorRunGen = ml->nextCursorRunGen;
            if (!ml->lastCursorActiveEpoch) {
                ++ml->nextCursorActiveEpoch;
                if (!ml->nextCursorActiveEpoch) ml->nextCursorActiveEpoch = 1;
                ml->lastCursorActiveEpoch = ml->nextCursorActiveEpoch;
            }
            stored.cursorActiveEpoch = ml->lastCursorActiveEpoch;
            return;
        }
        if (!ml->lastCursorRunGen) {
            ++ml->nextCursorRunGen;
            if (!ml->nextCursorRunGen) ml->nextCursorRunGen = 1;
            ml->lastCursorRunGen = ml->nextCursorRunGen;
        }
        if (!ml->lastCursorActiveEpoch) {
            ++ml->nextCursorActiveEpoch;
            if (!ml->nextCursorActiveEpoch) ml->nextCursorActiveEpoch = 1;
            ml->lastCursorActiveEpoch = ml->nextCursorActiveEpoch;
        }
        stored.cursorRunGen = ml->lastCursorRunGen;
        stored.cursorActiveEpoch = ml->lastCursorActiveEpoch;
        stored.cursorPositionCandidate = true;
    }

    // Walk and verify the entire 26C5035r TAILQ (head, prev-links, tail, acyclic, <= kMaxWalk).
    // Distinguishes a valid <=64 queue (valid=true, truncated=false), a legitimate >64 queue
    // whose first 64 links are all valid (valid=false, truncated=true), and a malformed/cyclic
    // queue (valid=false, truncated=false). Never mutates any byte.
    ShengQueueSnap shengValidateQueueLocked() const {
        ShengQueueSnap snap = {};
#if SHENG_DPU9_SCHED_MACOS_QUEUE
        if (sizeof(void *) != 8 || sizeof(IOMobileFramebufferLegacy) != 0x23a0 ||
            kLegacyCurrentSwap != 8192 || kRequestNext != 4040)
            return snap;
        auto *self = reinterpret_cast<const unsigned char *>(this);
        const void *headCell = self + 8200;
        const void *tailCell = self + 8208;
        const void *tailPtr = shengReadPtr(tailCell);
        const auto *node = static_cast<const OriginalLegacySwapRequest *>(shengReadPtr(headCell));
        if (!node) {
            snap.valid = (tailPtr == headCell);
            return snap;
        }
        const void *expectedPrev = headCell;
        while (node) {
            // Validate cycle and prev-link BEFORE checking kShengMaxQueueWalk so a 64-node
            // cycle (node 64's next pointing back into nodes[0..63]) is rejected as malformed
            // rather than misclassified as legitimate >64 truncation.
            for (unsigned i = 0; i < snap.count; ++i)
                if (snap.nodes[i] == node) return snap; // cycle
            if (shengReadPtr(shengPrevCell(node)) != expectedPrev) return snap;
            if (snap.count >= kShengMaxQueueWalk) {
                snap.truncated = true;
                return snap;
            }
            snap.nodes[snap.count++] = node;
            expectedPrev = shengNextCell(node);
            node = static_cast<const OriginalLegacySwapRequest *>(shengReadPtr(expectedPrev));
        }
        snap.valid = (tailPtr == expectedPrev);
#endif
        return snap;
    }

    bool shengPlanProtectedWithSnapLocked(const ValidatedPlan &p, bool canWalkQueue,
                                          const ShengQueueSnap *snap) const {
        if (!p.valid || !p.request) return false;
        if (!canWalkQueue) return true; // Off-gate: conservatively protect every valid plan before reading gate-owned state.
        if (p.cursorSuperseded) return true;
        if (mlIsLiveRequest(p.request)) return true;
        if (ml->claimedInFlight && p.request == ml->claimedRequest) return true;
        if (p.seq && (p.seq == ml->pendingCommitSeq || p.seq == ml->pendingCursorSeq ||
                      (ml->desktopGrant.active && p.seq == ml->desktopGrant.seq)))
            return true;
        for (unsigned i = 0; i < ml->pendingSupersedeCount; ++i)
            if (ml->pendingSupersede[i].request == p.request && ml->pendingSupersede[i].seq == p.seq)
                return true;
        if (snap) {
            if (!snap->valid) return true; // Oversized (truncated) or malformed queue: never evict.
            for (unsigned i = 0; i < snap->count; ++i)
                if (snap->nodes[i] == p.request) return true;
            return false;
        }
        if (mlIsQueuedSwap(p.request)) return true;
        return false;
    }

    // Side-effect-free timed eligibility probe using the exact clock and latch-up rules of presentNotDue().
    bool shengRequestDueNow(const OriginalLegacySwapRequest *request, uint64_t validatedMach) const {
#if SHENG_DPU9_SCHED_MACOS_QUEUE
        if (!gopTimedPresent || !request || !vsyncInterval || (!vsyncArmed && !latchRequest)) return true;
        uint64_t requested = 0;
        memcpy(&requested, reinterpret_cast<const unsigned char *>(request) + kRequestSwapInfoA, sizeof(requested));
        if (!requested) return true;
        uint64_t horizon = 0;
        nanoseconds_to_absolutetime(1000000000ull, &horizon);
        const uint64_t nowAbs = mach_absolute_time();
        uint64_t nowCont = mach_continuous_time();
        if (nowCont < nowAbs) nowCont = nowAbs;
        const uint64_t effPeriod = measuredPeriod ? measuredPeriod : vsyncInterval;
        const native_timed_present::Clock clock = {
            nowAbs, nowCont, vsyncPllAnchor, effPeriod, horizon, validatedMach, false, measuredPeriod != 0
        };
        return native_timed_present::due(native_timed_present::decide(requested, clock));
#else
        (void)request; (void)validatedMach;
        return true;
#endif
    }

    // Strict check that a validated plan is an untimed active pure-cursor swap (including
    // same-size/cross-size image changes and moves on a new image before it latches).
    // Excludes hide (!active), background, blank, timed, mixed, video, UBWC, scaled, deferred.
    bool shengUntimedActivePureCursorLocked(const ValidatedPlan &p) const {
        if (!p.valid || !p.tracked || !p.seq || p.cursorSuperseded || p.bgUpdated || p.blank)
            return false;
        if (isConfirmedDeferred(p.request)) return false;
        const unsigned idx = ml->cursorIndex();
        unsigned mask = 0;
        for (unsigned l = 0; l < native_dpu::kMaxLayers; ++l)
            if (p.layers[l].updated) mask |= (1u << l);
        if (mask != (1u << idx)) return false;
        const auto &c = p.layers[idx];
        if (!c.active || c.surface == nullptr || p.cursorMemory == nullptr ||
            c.video.enabled() || c.ubwc.active || c.geom.scaled() ||
            !c.geom.dw || !c.geom.dh || c.geom.dw > 256u || c.geom.dh > 256u)
            return false;
        uint64_t requested = 0;
#if defined(NATIVE_LEGACY_MACOS) && NATIVE_LEGACY_MACOS
        if (p.request) {
            memcpy(&requested, reinterpret_cast<const unsigned char *>(p.request) + kRequestSwapInfoA, sizeof(requested));
        }
#endif
        return requested == 0;
    }

    // Strict check that a validated plan is an untimed pure-cursor hide barrier (!active).
    bool shengUntimedPureCursorHideLocked(const ValidatedPlan &p) const {
        if (!p.valid || !p.tracked || !p.seq || p.cursorSuperseded || p.bgUpdated || p.timedRequest)
            return false;
        // A pure-cursor hide that leaves zero active layers is blank=true. Over a non-black solid
        // background it resolves to the claimable zero-layer background submission, so it stays a
        // serviceable hide barrier; only a black blank (unclaimable blank() path) is excluded.
        if (p.blank && (p.background & 0x00ffffffu) == 0u)
            return false;
        if (isConfirmedDeferred(p.request)) return false;
        const unsigned idx = ml->cursorIndex();
        unsigned mask = 0;
        for (unsigned l = 0; l < native_dpu::kMaxLayers; ++l)
            if (p.layers[l].updated) mask |= (1u << l);
        return mask == (1u << idx) && !p.layers[idx].active;
    }

    bool shengOlderHideBarrierLocked(const ValidatedPlan &cand, const ShengQueueSnap &q,
                                     unsigned foundIdx) const {
        if (foundIdx == 0 || foundIdx >= q.count) return false;
        if (!shengUntimedPureCursorHideLocked(cand)) return false;
        const unsigned curIdx = ml->cursorIndex();
        bool hasContentOrColorBg = (ml->curBackground & 0x00ffffffu) != 0u;
        for (unsigned l = 0; l < native_dpu::kMaxLayers && !hasContentOrColorBg; ++l) {
            if (l != curIdx && ml->curLayerState[l].active) hasContentOrColorBg = true;
        }
        if (!hasContentOrColorBg) return false;
        for (unsigned i = 0; i < foundIdx; ++i) {
            const ValidatedPlan *bp = shengPlanLocked(q.nodes[i]);
            // Prefix: newer untimed active pure-cursor swaps, including a newer show-after-hide
            // barrier (cursorActiveEpoch == 0) validated after this hide (e.g. [C4, S2, H1, M3]).
            if (!bp || !shengUntimedActivePureCursorLocked(*bp)) return false;
            if (cand.seq >= bp->seq) return false;
        }
        return true;
    }

    // Resolve the planes this swap would leave lit the way kickOnceMultiLayer() does. With none it
    // takes the black path, which resets the whole display state and must stay at the queue head.
    bool shengLeavesPlaneLitLocked(const ValidatedPlan &p) const {
        const unsigned idx = ml->cursorIndex();
        const bool staleCursor = shengStaleMixedCursorLocked(p, ml->latchedCursorSeq);
        for (unsigned l = 0; l < native_dpu::kMaxLayers; ++l) {
            const bool kept = !p.layers[l].updated || (l == idx && staleCursor);
            if (kept ? ml->curLayerState[l].active && ml->shownSlots[l] >= 0 : p.layers[l].active) return true;
        }
        return false;
    }

    // True when a content swap may run ahead of queued pure cursor moves. Such moves write only the
    // cursor plane, so they commute with every swap that leaves it alone: background writes, layers
    // switched off, partial or underlay geometry and empty updates never decide the order. A swap
    // left behind the head for any other reason waits for as long as 120 Hz moves keep arriving.
    // With allowMixedCursor an untimed or armed content+active-cursor swap such as 0x9 also
    // qualifies; the caller checks its cursor order. A cursor that a newer latched one made stale
    // is stripped at submission and no longer counts.
    // Display dimensions are passed in so no external calls occur while planLock holds interrupts disabled.
    bool shengEligibleDesktopPlanLocked(const ValidatedPlan &p, uint32_t dispW, uint32_t dispH,
                                        bool allowMixedCursor = false) const {
        if (!p.valid || !p.tracked || !p.seq || p.cursorSuperseded || p.blank) return false;
        if (isConfirmedDeferred(p.request)) return false;
        if (!dispW || !dispH) return false;
        const unsigned idx = ml->cursorIndex();
        unsigned mask = 0;
        for (unsigned l = 0; l < native_dpu::kMaxLayers; ++l)
            if (p.layers[l].updated) mask |= (1u << l);
        if ((mask & (1u << idx)) && !shengStaleMixedCursorLocked(p, ml->latchedCursorSeq)) {
            if (!allowMixedCursor || mask == (1u << idx)) return false;
#if SHENG_DPU9_SCHED_MACOS_QUEUE
            if (p.timedRequest && gopTimedPresent && !vsyncArmed && !latchRequest) return false;
#endif
            const auto &c = p.layers[idx];
            if (!c.active || p.cursorMemory == nullptr ||
                c.video.enabled() || c.ubwc.active || c.geom.scaled())
                return false;
        }
        for (unsigned l = 0; l < native_dpu::kMaxLayers; ++l) {
            const auto &b = p.layers[l];
            if (!b.updated || !b.active) continue;
            if (!b.surface || !b.geom.dw || !b.geom.dh ||
                b.geom.dx > dispW || b.geom.dw > dispW - b.geom.dx ||
                b.geom.dy > dispH || b.geom.dh > dispH - b.geom.dy)
                return false;
        }
        return shengLeavesPlaneLitLocked(p);
    }

    // Verify that promoting/protecting cand at q.nodes[candIdx] ahead of q.nodes[0..candIdx-1]
    // only bypasses untimed active pure-cursor swaps and never regresses cursor sequence order
    // when cand itself updates the cursor layer (cand.seq must be strictly older than every
    // cursor swap in front of it, restoring chronological order after TAILQ_INSERT_HEAD).
    bool shengPromotionCursorOrderSafeLocked(const ValidatedPlan &cand, const ShengQueueSnap &q,
                                             unsigned candIdx) const {
        if (candIdx == 0 || candIdx >= q.count) return false;
        const unsigned idx = ml->cursorIndex();
        const bool candTouchesCursor =
            cand.layers[idx].updated && !shengStaleMixedCursorLocked(cand, ml->latchedCursorSeq);
        for (unsigned i = 0; i < candIdx; ++i) {
            const ValidatedPlan *bp = shengPlanLocked(q.nodes[i]);
            if (!bp || !shengUntimedActivePureCursorLocked(*bp)) return false;
            // A newer show-after-hide barrier (cursorActiveEpoch == 0) in front may be bypassed
            // by older content (e.g. M1 in [C4, S3, M1, H2]); an older one may not.
            if (!bp->cursorActiveEpoch && cand.seq >= bp->seq) return false;
            if (bp->cursorActiveEpoch && candTouchesCursor && cand.seq >= bp->seq) return false;
        }
        return true;
    }

    // Bounded progress for [C3, C1/S1, M2]: verify target at q.nodes[foundIdx] is an older
    // untimed active pure-cursor predecessor (including a show-after-hide barrier with
    // cursorActiveEpoch == 0) behind strictly newer active pure-cursor nodes that directly
    // blocks the first eligible content/mixed swap behind it.
    bool shengMixedPredecessorCursorLocked(const ValidatedPlan &cand, const ShengQueueSnap &q,
                                           unsigned foundIdx, uint32_t dispW, uint32_t dispH) const {
        if (foundIdx == 0 || foundIdx >= q.count) return false;
        if (!shengUntimedActivePureCursorLocked(cand)) return false;
        // Preserved predecessors (not marked cursorSuperseded, e.g. guarded by an intervening
        // timed or hide barrier) remain eligible for bounded fairness service on !cursorTurn.
        for (unsigned i = 0; i < foundIdx; ++i) {
            const ValidatedPlan *bp = shengPlanLocked(q.nodes[i]);
            // Newer show-after-hide barriers (cursorActiveEpoch == 0) in front are allowed too
            // (e.g. C1 in [C5, S3, C1, H2, M4]).
            if (!bp || !shengUntimedActivePureCursorLocked(*bp)) return false;
            if (cand.seq >= bp->seq) return false;
        }
        // Show-after-hide barrier (cursorActiveEpoch == 0) behind strictly newer active
        // pure-cursor swaps while hardware cursor is hidden must always run ahead of them,
        // even with no trailing content swap.
        const unsigned idx = ml->cursorIndex();
        if (!cand.cursorActiveEpoch && !ml->curLayerState[idx].active) {
            // Do not run the show ahead of older eligible content behind it
            // (e.g. [C3, S2, D1] or [C4, S3, M1, H2] with the hardware cursor hidden).
            for (unsigned i = foundIdx + 1; i < q.count; ++i) {
                const ValidatedPlan *p = shengPlanLocked(q.nodes[i]);
                if (!p) break;
                if (shengUntimedActivePureCursorLocked(*p)) continue;
                if (shengEligibleDesktopPlanLocked(*p, dispW, dispH, true) && p->seq < cand.seq) return false;
                break;
            }
            return true;
        }
        for (unsigned i = foundIdx + 1; i < q.count; ++i) {
            const ValidatedPlan *p = shengPlanLocked(q.nodes[i]);
            if (!p) return false;
            if (shengUntimedActivePureCursorLocked(*p)) continue;
            if (shengUntimedPureCursorHideLocked(*p)) {
                if (cand.seq >= p->seq) return false;
                for (unsigned j = i + 1; j < q.count; ++j) {
                    const ValidatedPlan *np = shengPlanLocked(q.nodes[j]);
                    if (!np) return false;
                    if (shengUntimedActivePureCursorLocked(*np) || shengUntimedPureCursorHideLocked(*np)) continue;
                    return shengEligibleDesktopPlanLocked(*np, dispW, dispH, true);
                }
                // Head show-after-hide barrier (e.g. [S3, C1, H2]): the older predecessor is
                // serviced before the newer head show even without trailing content.
                const ValidatedPlan *headPlan0 = shengPlanLocked(q.nodes[0]);
                return headPlan0 && !headPlan0->cursorActiveEpoch &&
                       shengUntimedActivePureCursorLocked(*headPlan0);
            }
            if (!shengEligibleDesktopPlanLocked(*p, dispW, dispH, true)) return false;
            if (p->layers[idx].updated) return cand.seq < p->seq;
            // Pure content behind a show-after-hide barrier (cursorActiveEpoch == 0): promote the
            // show only when it is chronologically older than that content.
            return !cand.cursorActiveEpoch && cand.seq < p->seq;
        }
        return false;
    }

    // True when the hide barrier at q.nodes[hideIdx] is followed (after any pure-cursor or hide
    // nodes) by an eligible content/mixed swap, so servicing it unblocks content. Pure-cursor-only
    // queues such as sched 5 [cA2, cA1, cHide, cShow] keep head-first order.
    bool shengHideBlocksEligibleContentLocked(const ShengQueueSnap &q, unsigned hideIdx,
                                              uint32_t dispW, uint32_t dispH) const {
        if (hideIdx >= q.count) return false;
        for (unsigned k = hideIdx + 1; k < q.count; ++k) {
            const ValidatedPlan *kp = shengPlanLocked(q.nodes[k]);
            if (!kp) return false;
            if (shengUntimedActivePureCursorLocked(*kp) || shengUntimedPureCursorHideLocked(*kp)) continue;
            return shengEligibleDesktopPlanLocked(*kp, dispW, dispH, true);
        }
        return false;
    }

    // Strict check that a validated plan is a pure position-only cursor move on the currently
    // latched cursor surface and mapping generation (no hide, show, image replace, remap or UBWC).
    // Allows a return to the exact currently shown coordinates so move(100)->move(110)->move(100)
    // stays in the same cursorRunGen and can supersede stale move(110).
    bool shengPureCursorMoveLocked(const ValidatedPlan &p) const {
        if (!p.valid || !p.tracked || !p.seq || !p.cursorPositionCandidate || !p.cursorRunGen || p.cursorSuperseded)
            return false;
        if (isConfirmedDeferred(p.request)) return false;
        const unsigned idx = ml->cursorIndex();
        const auto &c = p.layers[idx];
        const auto &prev = ml->curLayerState[idx];
        const int slot = ml->shownSlots[idx];
        if (!c.active || !prev.active || slot < 0 || c.video.enabled() ||
            c.ubwc.active || c.geom.scaled() || prev.video.enabled() || prev.ubwc.active ||
            c.format != prev.format || c.transfer != prev.transfer || c.stride != prev.stride)
            return false;
        const auto &ds = ml->slots[slot];
        if (c.surface != ds.surface || p.cursorMemory != ds.memory || ds.ubwc.active) return false;
        auto g = c.geom;
        g.dx = prev.geom.dx;
        g.dy = prev.geom.dy;
        return g == prev.geom;
    }

    // Infallible atomic direct splice from a verified TAILQ position directly into
    // kLegacyCurrentSwap + ml->activeRequest. Validates every link and invariant before
    // the very first store; on failure returns false with zero byte mutations.
    bool shengAtomicClaimLocked(const OriginalLegacySwapRequest *target, uint64_t expectedSeq,
                                bool requireSuperseded, bool allowPromote = false,
                                bool allowAnyQueuedPos = false,
                                uint32_t dispW = 0, uint32_t dispH = 0) {
#if SHENG_DPU9_SCHED_MACOS_QUEUE
        if (!ml || !target || !expectedSeq || latchRequest || ml->activeRequest) return false;
        auto *self = reinterpret_cast<unsigned char *>(this);
        void *currentCell = self + kLegacyCurrentSwap;
        void *headCell = self + 8200;
        void *tailCell = self + 8208;
        if (shengReadPtr(currentCell) != nullptr) return false;

        const ShengQueueSnap q = shengValidateQueueLocked();
        if (!q.valid && !q.truncated) return false;
        if (!q.count) return false;

        const ValidatedPlan *tp = shengPlanLocked(target);
        if (!tp || tp->seq != expectedSeq || tp->cursorSuperseded != requireSuperseded) return false;
        if (requireSuperseded && seqOf(target) != 0) return false;

        if (q.truncated) {
            // Queue legitimately exceeds 64 entries (first 64 links verified acyclic with valid prev).
            // Allow strictly validated head-only forward progress (both normal head submission and
            // draining a superseded head cursor); forbid non-head promotion or deep splice.
            if (allowPromote || (!requireSuperseded && allowAnyQueuedPos)) return false;
            if (q.count < 2 || q.nodes[0] != target) return false;
            const OriginalLegacySwapRequest *nextNode = q.nodes[1];
            if (!nextNode || nextNode == target) return false;
            if (shengReadPtr(shengPrevCell(nextNode)) != shengNextCell(target)) return false;
            shengWritePtr(headCell, nextNode);
            shengWritePtr(shengPrevCell(nextNode), headCell);
            shengWritePtr(currentCell, target);
            ml->activeRequest = target;
            return true;
        }

        int foundIdx = -1;
        for (unsigned i = 0; i < q.count; ++i) {
            if (q.nodes[i] == target) { foundIdx = int(i); break; }
        }
        if (foundIdx < 0) return false;

        if (!requireSuperseded && foundIdx > 0 && !allowAnyQueuedPos) {
            // Promoting a desktop behind a prefix: requires explicit promotion authorization,
            // non-degraded capacity, revalidated eligible desktop predicate, and pure-cursor prefix.
            if (!allowPromote || ml->planCapacityDegraded) return false;
            const bool eligibleContent =
                shengEligibleDesktopPlanLocked(*tp, dispW, dispH, true) &&
                shengPromotionCursorOrderSafeLocked(*tp, q, unsigned(foundIdx));
            const bool eligiblePredCursor = !eligibleContent &&
                shengMixedPredecessorCursorLocked(*tp, q, unsigned(foundIdx), dispW, dispH);
            const bool eligibleHideBarrier = !eligibleContent && !eligiblePredCursor &&
                shengOlderHideBarrierLocked(*tp, q, unsigned(foundIdx));
            if (!eligibleContent && !eligiblePredCursor && !eligibleHideBarrier) return false;
        }

        // All invariants verified. Perform exact 4-store direct splice into family current_swap.
        void *prevLink = (foundIdx == 0) ? headCell : shengNextCell(q.nodes[foundIdx - 1]);
        const OriginalLegacySwapRequest *nextNode =
            (unsigned(foundIdx + 1) < q.count) ? q.nodes[foundIdx + 1] : nullptr;
        shengWritePtr(prevLink, nextNode);
        if (nextNode) {
            shengWritePtr(shengPrevCell(nextNode), prevLink);
        } else {
            shengWritePtr(tailCell, prevLink);
        }
        shengWritePtr(currentCell, target);
        ml->activeRequest = target;
        return true;
#else
        (void)target; (void)expectedSeq; (void)requireSuperseded;
        (void)allowPromote; (void)allowAnyQueuedPos; (void)dispW; (void)dispH;
        return false;
#endif
    }

    // Adopted / non-tracked head claim: runs full TAILQ structural validation (rejecting
    // self-cycles, bad prev links, and bad tail with 0 mutations), supports truncated >64
    // head-only progress, forbids superseded heads, and performs direct 4-store head splice.
    bool shengAtomicClaimHeadLocked(const OriginalLegacySwapRequest *target) {
#if SHENG_DPU9_SCHED_MACOS_QUEUE
        if (!ml || !target || latchRequest || ml->activeRequest) return false;
        auto *self = reinterpret_cast<unsigned char *>(this);
        void *currentCell = self + kLegacyCurrentSwap;
        void *headCell = self + 8200;
        void *tailCell = self + 8208;
        if (shengReadPtr(currentCell) != nullptr) return false;

        const ShengQueueSnap q = shengValidateQueueLocked();
        if (!q.valid && !q.truncated) return false;
        if (!q.count || q.nodes[0] != target) return false;
        if (const ValidatedPlan *tp = shengPlanLocked(target)) {
            if (tp->cursorSuperseded) return false;
        }
        if (q.truncated) {
            if (q.count < 2) return false;
            const OriginalLegacySwapRequest *nextNode = q.nodes[1];
            if (!nextNode || nextNode == target) return false;
            if (shengReadPtr(shengPrevCell(nextNode)) != shengNextCell(target)) return false;
            shengWritePtr(headCell, nextNode);
            shengWritePtr(shengPrevCell(nextNode), headCell);
            shengWritePtr(currentCell, target);
            ml->activeRequest = target;
            return true;
        }
        const OriginalLegacySwapRequest *nextNode = (q.count > 1) ? q.nodes[1] : nullptr;
        shengWritePtr(headCell, nextNode);
        if (nextNode) {
            shengWritePtr(shengPrevCell(nextNode), headCell);
        } else {
            shengWritePtr(tailCell, headCell);
        }
        shengWritePtr(currentCell, target);
        ml->activeRequest = target;
        return true;
#else
        (void)target;
        return false;
#endif
    }

    struct ShengClaimContext {
        void *self;
        const OriginalLegacySwapRequest *target;
        uint64_t expectedSeq;
        uint64_t expectedCancelGen;
        uint32_t dispW;
        uint32_t dispH;
        uint32_t slotMask;
        bool tracked;
        bool allowPromote;
        bool allowAuthorizedSleep;
        bool claimed;
    };

    bool shengPreMmioClaimOwnerImpl(ShengClaimContext &ctx) {
#if SHENG_DPU9_SCHED_MACOS_QUEUE
        if (!ml || !ctx.target) return false;
        // Gate ownership was verified by caller outside the leaf spinlock.
        // Preserve the existing authorized final display-sleep swap exception (disp-standby=0/1).
        const bool sleepOk = !systemSleepingNow() ||
            (ctx.allowAuthorizedSleep && isBlankIntentAuthorized() &&
             &sheng_display_standby_mmio_ready && sheng_display_standby_mmio_ready());
        if (!sleepOk || isStoppingOrStopped() || !directOn) return false;
        const IOInterruptState st = mlLock();
        bool ok = false;
        if (ml->cancelGen == ctx.expectedCancelGen && !latchRequest && !ml->activeRequest) {
            if (ctx.tracked && ctx.expectedSeq) {
                ok = shengAtomicClaimLocked(ctx.target, ctx.expectedSeq, false,
                                            ctx.allowPromote, false, ctx.dispW, ctx.dispH);
            } else {
                ok = !ctx.allowPromote && shengAtomicClaimHeadLocked(ctx.target);
            }
            if (ok) {
                ml->claimedInFlight = true;
                ml->claimedRequest = ctx.target;
                ml->claimedCancelGen = ctx.expectedCancelGen;
                ml->claimedSlotMask = ctx.slotMask;
                ctx.claimed = true;
            }
        }
        mlUnlock(st);
        return ok;
#else
        (void)ctx;
        return false;
#endif
    }

    // Compute absolute protection budget from first wait: min(4 ms, period/2, safe vblank slack).
    // Returns 0 when remaining time before the next vblank edge is at or below the 500 us margin.
    uint64_t shengComputeProtectBudgetAbs() const {
        uint64_t fourMs = 0;
        nanoseconds_to_absolutetime(4000000ull, &fourMs);
        const uint64_t effPeriod = measuredPeriod ? measuredPeriod : vsyncInterval;
        uint64_t budget = fourMs;
        if (effPeriod && (effPeriod / 2) < budget) budget = effPeriod / 2;
        if (effPeriod && vsyncPllAnchor) {
            const uint64_t now = mach_absolute_time();
            if (now >= vsyncPllAnchor) {
                const uint64_t elapsed = (now - vsyncPllAnchor) % effPeriod;
                const uint64_t toEdge = effPeriod - elapsed;
                // Keep at least 500 us margin before the next vblank edge.
                uint64_t margin = 0;
                nanoseconds_to_absolutetime(500000ull, &margin);
                if (toEdge <= margin) return 0;
                const uint64_t slack = toEdge - margin;
                if (slack < budget) budget = slack;
            }
        }
        return budget;
    }

    void shengClearDesktopGrant() {
        if (!ml) return;
        ml->desktopGrant = {};
        ml->fenceIdentityValid = false;
    }

    void shengArmDesktopGrant(const ValidatedPlan &plan, const int slots[native_dpu::kMaxLayers],
                              uint32_t contentMask) {
#if SHENG_DPU9_SCHED_MACOS_QUEUE
        if (!ml || !shengSchedEnabled() || !plan.tracked || !plan.seq || !fenceSince || !contentMask) return;
        bool same = ml->desktopGrant.active && ml->desktopGrant.request == plan.request &&
                    ml->desktopGrant.seq == plan.seq &&
                    ml->desktopGrant.contentMask == contentMask &&
                    ml->desktopGrant.recoveryEpoch == e1SurfEpoch;
        for (unsigned l = 0; same && l < native_dpu::kMaxLayers; ++l) {
            if (!(contentMask & (1u << l))) continue;
            if (slots[l] < 0 || ml->desktopGrant.slots[l] != slots[l] ||
                ml->desktopGrant.mappingSerials[l] != ml->mappingSerial[slots[l]])
                same = false;
        }
        if (same) return; // Never extend protectUntilAbs on subsequent cursor arrivals.
        const uint64_t budget = shengComputeProtectBudgetAbs();
        ml->desktopGrant = {};
        ml->desktopGrant.request = plan.request;
        ml->desktopGrant.seq = plan.seq;
        ml->desktopGrant.contentMask = contentMask;
        ml->desktopGrant.recoveryEpoch = e1SurfEpoch;
        ml->desktopGrant.waitStartAbs = fenceSince;
        uint64_t untilAbs = fenceSince + budget;
        {
            const IOInterruptState st = mlLock();
            ValidatedPlan *vp = shengPlanLocked(plan.request);
            if (vp && vp->seq == plan.seq) {
                if (vp->grantProtectUntilAbs && vp->grantProtectUntilAbs < untilAbs) {
                    untilAbs = vp->grantProtectUntilAbs;
                } else if (!vp->grantProtectUntilAbs || untilAbs < vp->grantProtectUntilAbs) {
                    vp->grantProtectUntilAbs = untilAbs;
                }
            }
            mlUnlock(st);
        }
        ml->desktopGrant.protectUntilAbs = untilAbs;
        for (unsigned l = 0; l < native_dpu::kMaxLayers; ++l) {
            const bool tracked = (contentMask & (1u << l)) != 0u && slots[l] >= 0;
            ml->desktopGrant.slots[l] = tracked ? slots[l] : -1;
            ml->desktopGrant.mappingSerials[l] = tracked ? ml->mappingSerial[slots[l]] : 0u;
        }
        ml->desktopGrant.active = true;
#else
        (void)plan; (void)slots; (void)contentMask;
#endif
    }

    // Cap the active fenceTimer to the remaining protection budget whenever a priority cursor
    // is waiting behind a protected desktop, so a 12 ms IRQ watchdog never overruns the 2 ms budget.
    void shengCapFenceTimerForGrant() {
#if SHENG_DPU9_SCHED_MACOS_QUEUE
        if (!ml || !ml->desktopGrant.active || !fenceTimer || !fenceFor ||
            fenceFor != ml->desktopGrant.request)
            return;
        const uint64_t now = mach_absolute_time();
        if (now >= ml->desktopGrant.protectUntilAbs) {
            fenceTimer->setTimeoutUS(1);
            return;
        }
        uint64_t remNs = 0;
        absolutetime_to_nanoseconds(ml->desktopGrant.protectUntilAbs - now, &remNs);
        uint32_t remUs = uint32_t((remNs + 999ull) / 1000ull);
        if (remUs < 1u) remUs = 1u;
        const uint32_t curUs = fenceWatchArmed ? 12000u : 200u;
        if (remUs < curUs) fenceTimer->setTimeoutUS(remUs);
#endif
    }

    // Verify that the protected desktop fence's mapping serial and GPU recovery epoch still match.
    bool shengDesktopGrantIdentityValidLocked(const ValidatedPlan &dp) const {
#if SHENG_DPU9_SCHED_MACOS_QUEUE
        if (!ml || !ml->desktopGrant.active || !ml->desktopGrant.contentMask) return false;
        if (e1HaveSurf && e1SurfEpoch != ml->desktopGrant.recoveryEpoch) return false;
        for (unsigned l = 0; l < native_dpu::kMaxLayers; ++l) {
            if (!(ml->desktopGrant.contentMask & (1u << l))) continue;
            const int slot = ml->desktopGrant.slots[l];
            if (slot < 0 || unsigned(slot) >= MultiLayerState::kMaxSlots) return false;
            if (ml->mappingSerial[slot] != ml->desktopGrant.mappingSerials[l]) return false;
            if (ml->slots[slot].surface != dp.layers[l].surface) return false;
        }
        return true;
#else
        (void)dp;
        return false;
#endif
    }

    // Check whether an active protected desktop wait is still valid and within budget
    // across a priority cursor arrival. Returns true to KEEP waiting; false to abandon.
    bool shengKeepProtectedDesktopWait(bool *outBudgetExpired, bool countMetric = false) {
        if (outBudgetExpired) *outBudgetExpired = false;
#if SHENG_DPU9_SCHED_MACOS_QUEUE
        if (!ml || !shengSchedEnabled() || !ml->desktopGrant.active ||
            !fenceFor || fenceFor != ml->desktopGrant.request)
            return false;
        if (systemSleepingNow() || panelPowerOff || standbyRequested ||
            ml->planCapacityDegraded || ml->needsWakeFrame)
            return false;
        if (e1HaveSurf && e1SurfEpoch != ml->desktopGrant.recoveryEpoch)
            return false;
        if (e1HaveSurf && &native_adreno_ring_done_lockfree != nullptr) {
            uint32_t lfDone[2] = {0, 0}, lfEpoch = 0;
            if (native_adreno_ring_done_lockfree(lfDone, &lfEpoch) &&
                lfEpoch != ml->desktopGrant.recoveryEpoch)
                return false;
        }
        const uint64_t now = mach_absolute_time();
        if (now >= ml->desktopGrant.protectUntilAbs) {
            if (outBudgetExpired) *outBudgetExpired = true;
            return false;
        }
        uint32_t dispW = 0, dispH = 0;
        getDisplayDimensions(&dispW, &dispH);
        bool keep = false;
        const IOInterruptState st = mlLock();
        const ShengQueueSnap q = shengValidateQueueLocked();
        if (q.valid && q.count) {
            int pos = -1;
            for (unsigned i = 0; i < q.count; ++i) {
                if (q.nodes[i] == fenceFor) { pos = int(i); break; }
            }
            if (pos > 0) {
                const ValidatedPlan *dp = shengPlanLocked(fenceFor);
                keep = dp && dp->seq == ml->desktopGrant.seq &&
                       shengDesktopGrantIdentityValidLocked(*dp) &&
                       shengEligibleDesktopPlanLocked(*dp, dispW, dispH, true) &&
                       shengPromotionCursorOrderSafeLocked(*dp, q, unsigned(pos));
            }
        }
        mlUnlock(st);
        if (keep && countMetric) {
            sheng_sched::add(sheng_sched::FenceProtected);
        }
        return keep;
#else
        (void)countMetric;
        return false;
#endif
    }

    // Capture strictly older, contiguous untimed active pure-cursor swaps sharing the same
    // cursorActiveEpoch behind headPlan BEFORE committing headPlan (crossing cursorRunGen
    // image-change boundaries while stopping at any hide/show, timed, mixed, blank, or bg
    // barrier). Captures up to the full supported queue depth (kMaxCapturedSupersede == 64).
    void shengCaptureSupersedeSetLocked(const ValidatedPlan &headPlan,
                                        MultiLayerState::CapturedCursor *outBuf,
                                        unsigned &outCount) const {
        outCount = 0;
        if (!ml || !shengSchedEnabled() || ml->planCapacityDegraded) return;
        const unsigned idx = ml->cursorIndex();
        if (!ml->curLayerState[idx].active || ml->shownSlots[idx] < 0) return;
        if (!headPlan.cursorActiveEpoch || !shengUntimedActivePureCursorLocked(headPlan)) return;
        const ShengQueueSnap q = shengValidateQueueLocked();
        if (!q.valid || q.count < 2) return;
        // Locate headPlan: the queue head for ordinary submission, or a promoted non-head
        // predecessor (e.g. C2 in [C5, C2, C1, H3, M4]) whose older same-epoch successors
        // behind it must still be captured so they cannot replay after it latches.
        unsigned selfIdx = q.count;
        for (unsigned i = 0; i < q.count; ++i) {
            if (q.nodes[i] == headPlan.request) { selfIdx = i; break; }
        }
        if (selfIdx >= q.count) return;
        for (unsigned i = selfIdx + 1; i < q.count && outCount < MultiLayerState::kMaxCapturedSupersede; ++i) {
            const OriginalLegacySwapRequest *node = q.nodes[i];
            const ValidatedPlan *p = shengPlanLocked(node);
            if (!p || p->cursorSuperseded) break;
            if (!shengUntimedActivePureCursorLocked(*p)) break;
            if (p->cursorActiveEpoch != headPlan.cursorActiveEpoch) break;
            if (p->seq >= headPlan.seq || p->validatedAtMach > headPlan.validatedAtMach) break;
            if (seqOf(node) != 0 || node == fenceFor || node == latchRequest ||
                node == ml->activeRequest || isConfirmedDeferred(node))
                break;
            outBuf[outCount++] = {node, p->seq, p->cursorRunGen, p->cursorActiveEpoch};
        }
    }

    struct ShengFoldedCursor {
        bool active;
        uint64_t seq;
        uint64_t runGen;
        uint64_t activeEpoch;
        OSObject *surface;
        const IOMemoryDescriptor *memory;
        native_dpu::Geometry geom;
    };

    // Off-lock check before folding a head cursor move into a promoted content swap:
    // 1. Live IOSurface descriptor and UBWC companion state still match the shown cursor slot.
    // 2. The cursor slot has no pending GPU producer fence on any ring (side-effect-free probe).
    bool shengFoldedCursorReady(const ShengFoldedCursor &fc, int slotIdx) const {
        if (shengFoldedCursorProducerDone(fc, slotIdx)) return true;
        sheng_sched::add(sheng_sched::FoldMissFence);
        return false;
    }

    bool shengFoldedCursorProducerDone(const ShengFoldedCursor &fc, int slotIdx) const {
#if SHENG_DPU9_SCHED_MACOS_QUEUE
        if (!fc.active || !fc.surface || !fc.memory || !ml ||
            slotIdx < 0 || unsigned(slotIdx) >= MultiLayerState::kMaxSlots)
            return false;
        const DirectSlot &ds = ml->slots[slotIdx];
        if (!ds.surface || !ds.memory || ds.surface != fc.surface || ds.memory != fc.memory ||
            ds.ubwc.active || ds.compMemory)
            return false;
        if (native_legacy_surface_descriptor(fc.surface) != fc.memory)
            return false;
        if (&native_dpu_ubwc_companion_matches && ds.anchorPhysical &&
            !native_dpu_ubwc_companion_matches(ds.anchorPhysical, nullptr, false))
            return false;
        const NativeDpuBackendOps *dpuOps = __atomic_load_n(&gDpuBackendOps, __ATOMIC_ACQUIRE);
        if (dpuOps && dpuOps->querySurfaceFences) {
            native_dpu::SurfaceKey key = {ds.physical, ds.midPhysical, ds.lastPhysical, ds.iova,
                ds.pages ? ds.pages : uint32_t((ds.memory->getLength() + 4095) / 4096),
                ds.used, ds.anchorPhysical};
            uint32_t sub = 0, ret = 0, bStatus = 0;
            return dpuOps->querySurfaceFences(dpuOps->context, &key, 1u, &sub, &ret, &bStatus) &&
                   int32_t(ret - sub) >= 0;
        }
        if (&native_adreno_surface_fence) {
            NativeAdrenoSurfaceFenceInfo sfi{};
            if (!native_adreno_surface_fence(ds.physical, ds.midPhysical, ds.lastPhysical, &sfi))
                return false;
            if (sfi.flags & 1u)
                return int32_t(sfi.global_retired - sfi.global_submitted) >= 0;
            const bool r0 = (sfi.surf_target[0] == 0) || (int32_t(sfi.ring_done[0] - sfi.surf_target[0]) >= 0);
            const bool r1 = (sfi.surf_target[1] == 0) || (int32_t(sfi.ring_done[1] - sfi.surf_target[1]) >= 0);
            return r0 && r1;
        }
        if (&native_adreno_both_rings_fences) {
            uint32_t r0s = 0, r0h = 0, r1s = 0, r1h = 0;
            return native_adreno_both_rings_fences(&r0s, &r0h, &r1s, &r1h) &&
                   int32_t(r0h - r0s) >= 0 && int32_t(r1h - r1s) >= 0;
        }
        if (&native_adreno_fences_detail) {
            uint32_t sub = 0, ret = 0, det[3] = {};
            return native_adreno_fences_detail(&sub, &ret, det) && int32_t(ret - sub) >= 0;
        }
        if (&native_adreno_fences) {
            uint32_t sub = 0, ret = 0;
            return native_adreno_fences(&sub, &ret) && int32_t(ret - sub) >= 0;
        }
        return false;
#else
        (void)fc; (void)slotIdx;
        return false;
#endif
    }

    // When submitting a promoted pure-content swap V behind an untimed, active, same-image
    // pure-cursor position move C at the queue head (with only contiguous same-epoch
    // pure-cursor swaps between C and V), fold C's cursor geometry into V so the backend
    // executes DpuCombined in a single vblank and retires C (plus older same-epoch moves
    // behind C) cleanly on V's hardware latch.
    static ShengFoldedCursor shengFoldMiss(unsigned why) {
        sheng_sched::add(why);
        return {};
    }

    ShengFoldedCursor shengCaptureFoldedHeadCursorLocked(
        const ValidatedPlan &contentPlan,
        const int slots[native_dpu::kMaxLayers],
        const native_dpu::LayerDesc descs[native_dpu::kMaxLayers],
        uint32_t dispW, uint32_t dispH,
        MultiLayerState::CapturedCursor *outBuf,
        unsigned &outCount) const {
        ShengFoldedCursor res{};
        outCount = 0;
        if (!ml || !shengSchedEnabled() || ml->planCapacityDegraded) return res;
        if (!contentPlan.valid || !contentPlan.tracked || !contentPlan.seq ||
            contentPlan.blank)
            return res;
        const unsigned idx = ml->cursorIndex();
        if (contentPlan.layers[idx].updated) return res;
        if (!descs[idx].active || slots[idx] < 0 || ml->shownSlots[idx] != slots[idx] ||
            !ml->curLayerState[idx].active || !ml->shownCursorSerial)
            return res;
        if (descs[idx].ubwc.active || descs[idx].video.enabled() || descs[idx].geom.scaled())
            return shengFoldMiss(sheng_sched::FoldMissImage);
        const auto &curSlot = ml->slots[slots[idx]];
        const auto &curShown = ml->curLayerState[idx];
        if (!curSlot.surface || !curSlot.memory || curSlot.ubwc.active) return res;
        const ShengQueueSnap q = shengValidateQueueLocked();
        if (!q.valid || q.count < 2) return res;
        const OriginalLegacySwapRequest *headReq = q.nodes[0];
        if (!headReq || headReq == contentPlan.request) return res;
        if (seqOf(headReq) != 0 || headReq == fenceFor || headReq == latchRequest ||
            headReq == ml->activeRequest || isConfirmedDeferred(headReq))
            return res;
        const ValidatedPlan *cp = shengPlanLocked(headReq);
        if (!cp || !cp->cursorActiveEpoch || !shengUntimedActivePureCursorLocked(*cp) ||
            (ml->latchedCursorSeq && cp->seq < ml->latchedCursorSeq))
            return shengFoldMiss(sheng_sched::FoldMissOrder);
        unsigned selfIdx = q.count;
        for (unsigned i = 1; i < q.count; ++i) {
            if (q.nodes[i] == contentPlan.request) { selfIdx = i; break; }
            const ValidatedPlan *bp = shengPlanLocked(q.nodes[i]);
            if (!bp || !shengUntimedActivePureCursorLocked(*bp) ||
                bp->cursorActiveEpoch != cp->cursorActiveEpoch ||
                bp->seq >= cp->seq)
                return shengFoldMiss(sheng_sched::FoldMissOrder);
        }
        if (selfIdx >= q.count) return res;
        // Never fold headReq ahead of an older cursor-touching/hide/mixed/blank swap
        // queued behind contentPlan (e.g. [C3(N+2), D1(N), M2(N+1)]), which would advance
        // latchedCursorSeq past M2 and break chronological cursor order.
        for (unsigned j = selfIdx + 1; j < q.count; ++j) {
            const ValidatedPlan *tp = shengPlanLocked(q.nodes[j]);
            if (!tp) return shengFoldMiss(sheng_sched::FoldMissOrder);
            if (tp->seq < cp->seq && (tp->layers[idx].updated || tp->blank)) {
                if (!shengUntimedActivePureCursorLocked(*tp) || tp->cursorActiveEpoch != cp->cursorActiveEpoch)
                    return shengFoldMiss(sheng_sched::FoldMissOrder);
            }
        }
        const auto &cl = cp->layers[idx];
        if (cl.surface != curSlot.surface || cp->cursorMemory != curSlot.memory ||
            cl.format != curShown.format || cl.transfer != curShown.transfer ||
            cl.stride != curShown.stride || cl.geom.scaled() ||
            cl.geom.sx != curShown.geom.sx || cl.geom.sy != curShown.geom.sy ||
            cl.geom.sw != curShown.geom.sw || cl.geom.sh != curShown.geom.sh ||
            cl.geom.dw != curShown.geom.dw || cl.geom.dh != curShown.geom.dh ||
            !cl.geom.dw || !cl.geom.dh ||
            cl.geom.dx > dispW || cl.geom.dw > dispW - cl.geom.dx ||
            cl.geom.dy > dispH || cl.geom.dh > dispH - cl.geom.dy)
            return shengFoldMiss(sheng_sched::FoldMissImage);
        outBuf[outCount++] = {headReq, cp->seq, cp->cursorRunGen, cp->cursorActiveEpoch};
        for (unsigned i = 1; i < q.count && outCount < MultiLayerState::kMaxCapturedSupersede; ++i) {
            if (i == selfIdx) continue;
            const OriginalLegacySwapRequest *node = q.nodes[i];
            const ValidatedPlan *p = shengPlanLocked(node);
            if (!p || p->cursorSuperseded) break;
            if (!shengUntimedActivePureCursorLocked(*p) || p->cursorActiveEpoch != cp->cursorActiveEpoch) {
                if (i < selfIdx) break;
                continue;
            }
            if (p->seq >= cp->seq || p->validatedAtMach > cp->validatedAtMach) break;
            if (seqOf(node) != 0 || node == fenceFor || node == latchRequest ||
                node == ml->activeRequest || isConfirmedDeferred(node))
                break;
            outBuf[outCount++] = {node, p->seq, p->cursorRunGen, p->cursorActiveEpoch};
        }
        res.active = true;
        res.seq = cp->seq;
        res.runGen = cp->cursorRunGen;
        res.activeEpoch = cp->cursorActiveEpoch;
        res.surface = cl.surface;
        res.memory = cp->cursorMemory;
        res.geom = cl.geom;
        return res;
    }

    // Called inside latchTick() ONLY AFTER a real, uncanceled hardware latch of headPlan.
    // Marks ONLY members of the pre-captured set that are still queued with matching
    // (seq, runGen, activeEpoch) and seq < expectedSeq (or <= expectedSeq when folded).
    void shengCommitSupersedeOnLatchLocked() {
        if (!ml) return;
        const unsigned count = ml->pendingSupersedeCount;
        const uint64_t expectedSeq = ml->pendingCursorSeq;
        const uint64_t expectedEpoch = ml->pendingCursorActiveEpoch;
        const uint64_t expectedCancel = ml->pendingCancelGen;
        const bool folded = ml->pendingCursorFolded;
        const uint64_t commitSeq = folded ? ml->pendingCommitCursorSeq : ml->pendingCommitSeq;
        ml->pendingSupersedeCount = 0;
        ml->pendingCursorSeq = 0;
        ml->pendingCursorRunGen = 0;
        ml->pendingCursorActiveEpoch = 0;
        ml->pendingCursorFolded = false;
        if (!count || !expectedSeq || !expectedEpoch || ml->latchCanceled ||
            expectedCancel != ml->cancelGen || expectedSeq != commitSeq)
            return;
        const unsigned idx = ml->cursorIndex();
        if (!ml->curLayerState[idx].active || ml->shownSlots[idx] < 0 || !ml->shownCursorSerial)
            return;
        const ShengQueueSnap q = shengValidateQueueLocked();
        if ((!q.valid && !q.truncated) || !q.count) return;
        bool marked = false;
        for (unsigned i = 0; i < count; ++i) {
            const auto &e = ml->pendingSupersede[i];
            const bool seqBad = folded ? (e.seq > expectedSeq) : (e.seq >= expectedSeq);
            if (!e.request || !e.seq || seqBad || e.activeEpoch != expectedEpoch) break;
            if (q.valid) {
                bool inQueue = false;
                for (unsigned j = 0; j < q.count; ++j)
                    if (q.nodes[j] == e.request) { inQueue = true; break; }
                if (!inQueue) break;
            }
            // When q.truncated is true (queue > 64 due to priority insertions during latch),
            // every pre-captured entry was verified queued at capture time, cancelGen is
            // unchanged, and retirement calls removeValidated(). Matching (seq, runGen, activeEpoch)
            // in ml->plans[] proves it is still queued (whether inside 0..63 or pushed past 64).
            // Stop at the first invalidated or revalidated-as-barrier entry to preserve prefix continuity.
            if (seqOf(e.request) != 0 || e.request == fenceFor ||
                e.request == ml->activeRequest || isConfirmedDeferred(e.request))
                break;
            ValidatedPlan *p = shengPlanLocked(e.request);
            const bool pSeqBad = !p || p->seq != e.seq || (folded ? (p->seq > expectedSeq) : (p->seq >= expectedSeq));
            if (pSeqBad ||
                p->cursorRunGen != e.runGen || p->cursorActiveEpoch != e.activeEpoch ||
                p->cursorSuperseded || !shengUntimedActivePureCursorLocked(*p))
                break;
            p->cursorSuperseded = true;
            sheng_sched::add(sheng_sched::CursorSuperseded);
            marked = true;
        }
        if (marked) mlSyncValidatedStateLocked();
    }

    // Mark queued untimed active pure-cursor swaps strictly older than ml->latchedCursorSeq
    // (e.g. a yielded show barrier S1 in [C4, S1, D2] or older cursor behind a mixed swap)
    // as cursorSuperseded so shengDrainSupersededIfAny() drains them with full SnapshotPin,
    // SwapInfo headroom, 4-drain cap, and atomic sequence-checked claim safeguards.
    // Preserves timed cursor barriers (requested != 0) and queues containing a hide barrier.
    // An older untimed content swap that also hides the cursor keeps only its content: the newer
    // cursor on screen already replaced that hide, which would otherwise hold the content back
    // for as long as moves arrive and then hide the visible cursor.
    void shengMarkStaleCursorsOnLatchLocked() {
#if SHENG_DPU9_SCHED_MACOS_QUEUE
        if (!ml || !shengSchedEnabled() || !ml->latchedCursorSeq || ml->planCapacityDegraded) return;
        const unsigned idx = ml->cursorIndex();
        // A hide jumps the queue like any cursor swap. Once it is the newest state shown, the moves
        // it passed are as stale as those behind a newer move and would bring the cursor back. An
        // older hide among them is no barrier then, since the cursor is off either way.
        const bool newestHidden = !ml->curLayerState[idx].active;
        if (newestHidden && ml->latchedCursorSeq != ml->latchedCursorHideSeq) return;
        const ShengQueueSnap q = shengValidateQueueLocked();
        if (!q.valid || !q.count) return;
        const unsigned scanLimit = q.count;
        bool marked = false;
        // When a hide is still the newest state to have latched, an older show is only replaying.
        const bool newestShown = ml->latchedCursorSeq > ml->latchedCursorHideSeq;
        for (unsigned i = 0; newestShown && i < q.count; ++i) {
            ValidatedPlan *p = shengPlanLocked(q.nodes[i]);
            if (!p || !p->tracked || !p->seq || p->seq >= ml->latchedCursorSeq || p->timedRequest || p->blank ||
                !p->layers[idx].updated || p->layers[idx].active || q.nodes[i] == latchRequest ||
                q.nodes[i] == ml->activeRequest || isConfirmedDeferred(q.nodes[i]))
                continue;
            bool content = p->bgUpdated;
            for (unsigned l = 0; l < native_dpu::kMaxLayers; ++l) content |= l != idx && p->layers[l].updated;
            if (!content) continue;
            p->layers[idx].updated = false;
            marked = true;
        }
        if (marked) mlSyncValidatedStateLocked();
        uint64_t maxTimedBelowLatch = 0;
        for (unsigned i = 0; i < q.count; ++i) {
            const OriginalLegacySwapRequest *node = q.nodes[i];
            const ValidatedPlan *p = shengPlanLocked(node);
            if (!p) return;
            if (!p->seq || p->seq >= ml->latchedCursorSeq) continue;
            if (!newestHidden && p->layers[idx].updated && !p->layers[idx].active) return;
            if (p->layers[idx].updated || p->blank) {
                uint64_t reqTime = 0;
                memcpy(&reqTime, reinterpret_cast<const unsigned char *>(node) + kRequestSwapInfoA, sizeof(reqTime));
                if (reqTime != 0 && p->seq > maxTimedBelowLatch)
                    maxTimedBelowLatch = p->seq;
            }
        }
        marked = false;
        for (unsigned i = 0; i < scanLimit; ++i) {
            const OriginalLegacySwapRequest *node = q.nodes[i];
            ValidatedPlan *p = shengPlanLocked(node);
            if (!p) break;
            if (!newestHidden && p->layers[idx].updated && !p->layers[idx].active) break; // Stop at any in-place revalidated hide barrier.
            if (seqOf(node) != 0 || node == fenceFor || node == latchRequest ||
                node == ml->activeRequest || isConfirmedDeferred(node))
                continue;
            if (p->cursorSuperseded || !p->seq || p->seq >= ml->latchedCursorSeq) continue;
            if (maxTimedBelowLatch && p->seq < maxTimedBelowLatch) continue; // Respect any timed barrier in (p->seq, latchedCursorSeq).
            if (!shengUntimedActivePureCursorLocked(*p)) continue;
            p->cursorSuperseded = true;
            sheng_sched::add(sheng_sched::CursorSuperseded);
            marked = true;
        }
        if (marked) mlSyncValidatedStateLocked();
#endif
    }

    // Drain up to 4 superseded pure-position cursors per outer kick via direct splice +
    // unshown retireSwap(req, true, 0). Never touches hardware, ScanReturn, or fairness turn.
    // Returns true whenever a superseded cursor was drained OR superseded work exists and is
    // temporarily blocked (SnapshotPin / drain budget / held SwapInfo ring headroom), so
    // superseded requests can NEVER fall through into ordinary submission or failure retirement.
    bool shengDrainSupersededIfAny() {
#if SHENG_DPU9_SCHED_MACOS_QUEUE
        if (!ml || !shengSchedEnabled() || ml->retireDepth || latchRequest || ml->activeRequest)
            return false;
        if (!shengOnWorkLoopGate() || isStoppingOrStopped()) return false;

        bool anySup = false;
        {
            const IOInterruptState st = mlLock();
            shengMarkStaleCursorsOnLatchLocked();
            const ShengQueueSnap q = shengValidateQueueLocked();
            if ((q.valid || q.truncated) && q.count) {
                // On a truncated (>64) queue, only a superseded head can be spliced safely.
                const unsigned scanLimit = q.truncated ? 1u : q.count;
                for (unsigned i = 0; i < scanLimit; ++i) {
                    const ValidatedPlan *p = shengPlanLocked(q.nodes[i]);
                    if (p && p->cursorSuperseded) { anySup = true; break; }
                }
            }
            mlUnlock(st);
        }
        if (!anySup) return false;

        if (snapshotPin.active() || snapshotPin.hasDeferredRetire()) {
            ml->pinDeferredDrain = true;
            sheng_sched::add(sheng_sched::DrainPinDeferred);
            return true;
        }

        // Preserve at least one free SwapInfo slot for real shown completions when notifications
        // are held, preventing unshown superseded drains from evicting an older held shown record.
        {
            uint16_t held = 0;
            memcpy(&held, reinterpret_cast<const unsigned char *>(this) + kLegacySwapInfoHeld, sizeof(held));
            if (held) {
                const unsigned used = (swapInfoWrite + kSwapInfoRing - swapInfoRead) % kSwapInfoRing;
                const unsigned freeSlots = (kSwapInfoRing - 1u) - used;
                if (freeSlots <= 1u) {
                    sheng_sched::add(sheng_sched::DrainThrottled);
                    shengArmContinuationTimer();
                    return true;
                }
            }
        }

        const OriginalLegacySwapRequest *claimed = nullptr;
        bool moreRemaining = false;
        bool claimFailed = false;
        {
            const IOInterruptState st = mlLock();
            const ShengQueueSnap q = shengValidateQueueLocked();
            if ((q.valid || q.truncated) && q.count) {
                const unsigned scanLimit = q.truncated ? 1u : q.count;
                for (unsigned i = 0; i < scanLimit; ++i) {
                    const ValidatedPlan *p = shengPlanLocked(q.nodes[i]);
                    if (!p || !p->cursorSuperseded) continue;
                    if (!ml->drainBudgetRemaining) {
                        moreRemaining = true;
                        break;
                    }
                    if (shengAtomicClaimLocked(q.nodes[i], p->seq, true, false, !q.truncated)) {
                        claimed = q.nodes[i];
                        --ml->drainBudgetRemaining;
                        break;
                    }
                    claimFailed = true;
                    break;
                }
            }
            mlUnlock(st);
        }
        if (claimed) {
            sheng_sched::add(sheng_sched::CursorDrained);
            const bool prevUnshown = ml->unshownRetire;
            ml->unshownRetire = true;
            const bool retired = retireSwap(claimed, true, 0);
            ml->unshownRetire = prevUnshown;
            if (!retired) {
                ml->activeRequest = nullptr;
            }
            rekick = true;
            return true;
        }
        if (moreRemaining || claimFailed) {
            sheng_sched::add(sheng_sched::DrainThrottled);
            shengArmContinuationTimer();
            return true;
        }
#endif
        return false;
    }

    void shengArmContinuationTimer() {
        if (!ml || latchRequest || wakePollArmed) return;
        ml->drainContinuationArmed = true;
        if (latchTimer) latchTimer->setTimeoutUS(50);
    }

    // Select the single request to dispatch in kickOnce() under single-owner fairness.
    // Returns nullptr if queue is empty; sets promotedDesktop / cursorYielded for metrics.
    struct ShengPick {
        const OriginalLegacySwapRequest *request;
        bool promotedDesktop;
        bool cursorYielded;
        bool competingPair;
        bool promotedPredecessor;
        bool promotedChronoCursor;
    };

    // Content waiting behind a cursor-only head, and why it cannot go first.
    struct ShengWaiting {
        const OriginalLegacySwapRequest *request;
        uint64_t headSeq, seq, validatedAt;
        bool timed;
        unsigned reason;
    };

    ShengWaiting shengWaitingContentLocked(const ShengQueueSnap &q, uint32_t dispW, uint32_t dispH) const {
        const unsigned idx = ml->cursorIndex();
        const auto cursorOnly = [&](const ValidatedPlan &p) {
            if (p.bgUpdated || !p.layers[idx].updated) return false;
            for (unsigned l = 0; l < native_dpu::kMaxLayers; ++l)
                if (l != idx && p.layers[l].updated) return false;
            return true;
        };
        const ValidatedPlan *hp = q.count ? shengPlanLocked(q.nodes[0]) : nullptr;
        if (!hp || !cursorOnly(*hp)) return {};
        for (unsigned i = 1; i < q.count; ++i) {
            const ValidatedPlan *p = shengPlanLocked(q.nodes[i]);
            if (!p) return {q.nodes[i], hp->seq, 0, 0, false, sheng_sched::RejOther};
            if (cursorOnly(*p)) continue;
            const unsigned reason =
                p->blank || !shengLeavesPlaneLitLocked(*p) ? sheng_sched::RejBlank :
                p->layers[idx].updated && !p->layers[idx].active ? sheng_sched::RejHide :
                shengEligibleDesktopPlanLocked(*p, dispW, dispH, true) ? sheng_sched::RejOrder :
                sheng_sched::RejOther;
            return {q.nodes[i], hp->seq, p->seq, p->validatedAtMach, p->timedRequest, reason};
        }
        return {};
    }

    // Account for running cursor swap cursorSeq while w waits. Polling its fence picks the same pair
    // again right away, which only extends the wait. reason AllWords means a plain fairness yield.
    void shengNoteBypass(const ShengWaiting &w, uint64_t cursorSeq, unsigned reason) const {
        if (!w.request) return;
        const bool future = w.timed && !shengRequestDueNow(w.request, w.validatedAt);
        static uint64_t last[2][2]; // Work loop gate only.
        uint64_t *pair = last[future];
        const bool repeated = pair[0] == cursorSeq && pair[1] == w.seq;
        pair[0] = cursorSeq;
        pair[1] = w.seq;
        if (!repeated) sheng_sched::add(future ? sheng_sched::RejFuture : reason);
        if (future) return;
        if (!repeated) sheng_sched::add(sheng_sched::Bypass);
        const uint64_t now = mach_absolute_time();
        if (w.timed || !w.validatedAt || now <= w.validatedAt) return;
        uint64_t ns = 0;
        absolutetime_to_nanoseconds(now - w.validatedAt, &ns);
        sheng_sched::recordMax(sheng_sched::BypassMaxUs, ns / 1000u);
    }

    // Cursor of a promotable swap that updates no active content. The desktop grant that bounds a
    // fence wait covers only active content, so this swap may go ahead of the head only once its
    // cursor is finished; otherwise it would hold every later move for that whole fence.
    ShengFoldedCursor shengUngrantedCursorLocked(const OriginalLegacySwapRequest *cand) const {
        const ValidatedPlan *p = shengPlanLocked(cand);
        const unsigned idx = ml->cursorIndex();
        if (!p || !p->layers[idx].updated || !p->layers[idx].active ||
            shengStaleMixedCursorLocked(*p, ml->latchedCursorSeq))
            return {};
        for (unsigned l = 0; l < native_dpu::kMaxLayers; ++l)
            if (l != idx && p->layers[l].updated && p->layers[l].active) return {};
        const auto &c = p->layers[idx];
        return {true, p->seq, p->cursorRunGen, p->cursorActiveEpoch, c.surface, p->cursorMemory, c.geom};
    }

    // An untimed swap can wait for the head move, which makes its cursor stale. A timed one never
    // gets stale: with an image that is not mapped yet it goes once, and that attempt maps it.
    bool shengUngrantedCursorBlocked(const ShengFoldedCursor &c, bool timed) const {
        if (!c.active) return false;
        for (unsigned s = 0; s < MultiLayerState::kMaxSlots; ++s)
            if (ml->slots[s].surface == c.surface && ml->slots[s].memory == c.memory)
                return !shengFoldedCursorProducerDone(c, int(s));
        return !timed;
    }

    ShengPick shengPickNextRequest() {
        ShengPick pick = {pendingSwapRequest(), false, false, false, false, false};
#if SHENG_DPU9_SCHED_MACOS_QUEUE
        if (!ml || !shengSchedEnabled() || !pick.request || ml->planCapacityDegraded)
            return pick;
        const unsigned curIdx = ml->cursorIndex();
        if (directBoot || ml->needsWakeFrame)
            return pick;
        const NativeDpuBackendOps *curOps = __atomic_load_n(&gDpuBackendOps, __ATOMIC_ACQUIRE);
        if (curOps && curOps == ml->checkedUnsupportedOps)
            return pick;

        // If a protected desktop grant is still active behind a priority cursor, keep servicing
        // it until ready or expired. When fenceFor IS still the head, keep desktopGrant intact
        // so kickOnceMultiLayer() can verify slot/mappingSerial/recoveryEpoch identity.
        if (ml->desktopGrant.active && fenceFor == ml->desktopGrant.request &&
            fenceFor != pendingSwapRequest()) {
            bool expired = false;
            if (shengKeepProtectedDesktopWait(&expired)) {
                pick.request = ml->desktopGrant.request;
                pick.promotedDesktop = true;
                pick.competingPair = true;
                pick.promotedChronoCursor = (ml->desktopGrant.contentMask & (1u << curIdx)) != 0u;
                return pick;
            }
            if (expired) {
                sheng_sched::add(sheng_sched::FenceBudgetExpired);
                sheng_swap::add(sheng_swap::BudgetExpired);
                if (ml->desktopGrant.seq) ml->predecessorYieldSeq = ml->desktopGrant.seq;
                ml->cursorTurn = true;
            }
            shengClearDesktopGrant();
            shengAbandon(false);
            mlReleaseReservations();
            disarmFenceWatch();
            if (fenceTimer) fenceTimer->cancelTimeout();
            fenceFor = nullptr; fenceTarget = 0; fenceTarget1 = 0;
            fenceSince = 0; fenceCaptured = false; fenceSlow = false;
        }

        uint32_t dispW = 0, dispH = 0;
        getDisplayDimensions(&dispW, &dispH);

        const OriginalLegacySwapRequest *desktopCand = nullptr;
        uint64_t desktopCandSeq = 0;
        uint64_t desktopValMach = 0;
        bool candIsPredecessor = false;
        bool candChronoCursor = false;
        bool headIsPureCursor = false;
        bool headIsShowBarrier = false;
        unsigned qDepth = 0;
        ShengWaiting waiting{};
        ShengFoldedCursor ungranted{};
        {
            const IOInterruptState st = mlLock();
            const ShengQueueSnap q = shengValidateQueueLocked();
            if (q.valid && q.count) {
                qDepth = q.count;
                waiting = shengWaitingContentLocked(q, dispW, dispH);
                const ValidatedPlan *hp = shengPlanLocked(q.nodes[0]);
                if (hp && !hp->cursorActiveEpoch && shengUntimedActivePureCursorLocked(*hp)) {
                    // Show-after-hide barrier at the head (e.g. [S2, H1, D3] after C4 ran in
                    // [C4, S2, H1, D3]): an older hide behind it that blocks eligible content is
                    // serviced first so the newer show is not executed before the older hide.
                    headIsShowBarrier = true;
                    for (unsigned j = 1; j < q.count; ++j) {
                        const ValidatedPlan *np = shengPlanLocked(q.nodes[j]);
                        if (!np) break;
                        if (shengUntimedActivePureCursorLocked(*np)) continue;
                        if (!shengUntimedPureCursorHideLocked(*np) && np->seq < hp->seq &&
                            shengEligibleDesktopPlanLocked(*np, dispW, dispH, true) &&
                            shengPromotionCursorOrderSafeLocked(*np, q, j)) {
                            // Older content/mixed swap behind the newer head show
                            // (e.g. [S3, M1, H2]): service it before the show.
                            desktopCand = q.nodes[j];
                            desktopCandSeq = np->seq;
                            desktopValMach = np->validatedAtMach;
                            candChronoCursor = true;
                            break;
                        }
                        if (shengUntimedPureCursorHideLocked(*np) && np->seq < hp->seq) {
                            if (shengOlderHideBarrierLocked(*np, q, j)) {
                                desktopCand = q.nodes[j];
                                desktopCandSeq = np->seq;
                                desktopValMach = np->validatedAtMach;
                                candIsPredecessor = true;
                                // Older hide precedes the newer head show chronologically.
                                candChronoCursor = true;
                            } else {
                                // Older cursor predecessor between the head show and the hide
                                // (e.g. [S3, C1, H2, D4]): service it before the head show.
                                const ValidatedPlan *bestPred = nullptr;
                                unsigned bestIdx = 0;
                                for (unsigned k = 1; k < j; ++k) {
                                    const ValidatedPlan *bp = shengPlanLocked(q.nodes[k]);
                                    if (bp && bp->seq < np->seq &&
                                        (!bestPred || bp->seq > bestPred->seq) &&
                                        shengMixedPredecessorCursorLocked(*bp, q, k, dispW, dispH)) {
                                        bestPred = bp;
                                        bestIdx = k;
                                    }
                                }
                                if (bestPred) {
                                    desktopCand = q.nodes[bestIdx];
                                    desktopCandSeq = bestPred->seq;
                                    desktopValMach = bestPred->validatedAtMach;
                                    candIsPredecessor = true;
                                    candChronoCursor = !(ml->latchedCursorSeq && bestPred->seq < ml->latchedCursorSeq);
                                }
                            }
                        }
                        break;
                    }
                }
                if (hp && hp->cursorActiveEpoch && shengUntimedActivePureCursorLocked(*hp)) {
                    headIsPureCursor = true;
                    for (unsigned i = 1; i < q.count; ++i) {
                        const ValidatedPlan *p = shengPlanLocked(q.nodes[i]);
                        if (!p) break;
                        if (p->cursorActiveEpoch && shengUntimedActivePureCursorLocked(*p)) continue;
                        if (!p->cursorActiveEpoch && shengUntimedActivePureCursorLocked(*p)) {
                            // Show-after-hide barrier S1 blocking eligible content/mixed behind it:
                            // promote S1 itself as a predecessor (even while hardware cursor is still hidden).
                            if (shengMixedPredecessorCursorLocked(*p, q, i, dispW, dispH)) {
                                desktopCand = q.nodes[i];
                                desktopCandSeq = p->seq;
                                desktopValMach = p->validatedAtMach;
                                candIsPredecessor = true;
                                candChronoCursor = !(ml->latchedCursorSeq && p->seq < ml->latchedCursorSeq);
                                break;
                            }
                            // Reordered show/hide barriers (e.g. [C4, S2, H1, M3]): a newer
                            // show-after-hide S2 in front of an older hide H1 is not itself a
                            // predecessor, but the older hide behind it can be serviced on
                            // !cursorTurn so H1 and the content behind it make bounded progress.
                            for (unsigned j = i + 1; j < q.count; ++j) {
                                const ValidatedPlan *np = shengPlanLocked(q.nodes[j]);
                                if (!np) break;
                                if (shengUntimedActivePureCursorLocked(*np)) continue;
                                if (!shengUntimedPureCursorHideLocked(*np) && np->seq < p->seq &&
                                    shengEligibleDesktopPlanLocked(*np, dispW, dispH, true) &&
                                    shengPromotionCursorOrderSafeLocked(*np, q, j)) {
                                    // Older content/mixed swap between the newer show and a later
                                    // hide (e.g. [C4, S3, M1, H2]): service it ahead of the show.
                                    desktopCand = q.nodes[j];
                                    desktopCandSeq = np->seq;
                                    desktopValMach = np->validatedAtMach;
                                    candChronoCursor = true;
                                    break;
                                }
                                if (shengUntimedPureCursorHideLocked(*np) && np->seq < p->seq &&
                                    shengHideBlocksEligibleContentLocked(q, j, dispW, dispH)) {
                                    if (shengOlderHideBarrierLocked(*np, q, j)) {
                                        desktopCand = q.nodes[j];
                                        desktopCandSeq = np->seq;
                                        desktopValMach = np->validatedAtMach;
                                        candIsPredecessor = true;
                                        // Older hide precedes the newer show chronologically.
                                        candChronoCursor = true;
                                    } else {
                                        // Older cursor predecessor between the show and the hide
                                        // (e.g. [C5, S3, C1, H2, M4]): service the newest such
                                        // predecessor strictly older than the hide first.
                                        const ValidatedPlan *bestPred = nullptr;
                                        unsigned bestIdx = 0;
                                        for (unsigned k = i + 1; k < j; ++k) {
                                            const ValidatedPlan *bp = shengPlanLocked(q.nodes[k]);
                                            if (bp && bp->seq < np->seq &&
                                                (!bestPred || bp->seq > bestPred->seq) &&
                                                shengMixedPredecessorCursorLocked(*bp, q, k, dispW, dispH)) {
                                                bestPred = bp;
                                                bestIdx = k;
                                            }
                                        }
                                        if (bestPred) {
                                            desktopCand = q.nodes[bestIdx];
                                            desktopCandSeq = bestPred->seq;
                                            desktopValMach = bestPred->validatedAtMach;
                                            candIsPredecessor = true;
                                            candChronoCursor = false;
                                        }
                                    }
                                }
                                break;
                            }
                            break;
                        }
                        if (shengUntimedPureCursorHideLocked(*p)) {
                            // Older untimed pure-cursor hide barrier behind newer priority cursors
                            // (e.g. [C4, H1, M2]): service H1 on !cursorTurn for bounded progress.
                            if (shengOlderHideBarrierLocked(*p, q, i)) {
                                desktopCand = q.nodes[i];
                                desktopCandSeq = p->seq;
                                desktopValMach = p->validatedAtMach;
                                candIsPredecessor = true;
                                candChronoCursor = false;
                            } else if (hp->seq >= p->seq) {
                                // Hide barrier blocked by older cursor predecessor(s) (e.g. [C4, C1, H2, M3]):
                                // promote the newest coalescible predecessor strictly older than H2.
                                const ValidatedPlan *bestPred = nullptr;
                                unsigned bestIdx = 0;
                                for (unsigned j = 1; j < i; ++j) {
                                    const ValidatedPlan *bp = shengPlanLocked(q.nodes[j]);
                                    if (bp && bp->seq < p->seq &&
                                        (!bestPred || bp->seq > bestPred->seq) &&
                                        shengMixedPredecessorCursorLocked(*bp, q, j, dispW, dispH)) {
                                        bestPred = bp;
                                        bestIdx = j;
                                    }
                                }
                                if (bestPred) {
                                    desktopCand = q.nodes[bestIdx];
                                    desktopCandSeq = bestPred->seq;
                                    desktopValMach = bestPred->validatedAtMach;
                                    candIsPredecessor = true;
                                    candChronoCursor = false;
                                }
                            }
                            break;
                        }
                        if (shengEligibleDesktopPlanLocked(*p, dispW, dispH, true)) {
                            if (shengPromotionCursorOrderSafeLocked(*p, q, i)) {
                                desktopCand = q.nodes[i];
                                desktopCandSeq = p->seq;
                                desktopValMach = p->validatedAtMach;
                                candChronoCursor = p->layers[curIdx].updated &&
                                    !shengStaleMixedCursorLocked(*p, ml->latchedCursorSeq);
                            } else if (p->layers[curIdx].updated) {
                                // If head cursor already precedes M (e.g. [C2, C1, M3]), let head run
                                // and supersede older same-epoch cursors instead of promoting C1.
                                if (hp->seq < p->seq) break;
                                // Mixed swap M blocked by older cursor predecessor(s) behind a newer head
                                // (e.g. [C3, C1, M2] or [C4, C2, C1, M3]): promote the newest coalescible
                                // predecessor strictly older than M so older ones drain on latch.
                                const ValidatedPlan *bestPred = nullptr;
                                unsigned bestIdx = 0;
                                for (unsigned j = 1; j < i; ++j) {
                                    const ValidatedPlan *bp = shengPlanLocked(q.nodes[j]);
                                    if (bp && bp->seq < p->seq &&
                                        (!bestPred || bp->seq > bestPred->seq) &&
                                        shengMixedPredecessorCursorLocked(*bp, q, j, dispW, dispH)) {
                                        bestPred = bp;
                                        bestIdx = j;
                                    }
                                }
                                if (bestPred) {
                                    desktopCand = q.nodes[bestIdx];
                                    desktopCandSeq = bestPred->seq;
                                    desktopValMach = bestPred->validatedAtMach;
                                    candIsPredecessor = true;
                                    candChronoCursor = !(ml->latchedCursorSeq && bestPred->seq < ml->latchedCursorSeq);
                                }
                            }
                        }
                        break; // Stop at first non-cursor barrier.
                    }
                }
            }
            if (desktopCand && !candIsPredecessor) ungranted = shengUngrantedCursorLocked(desktopCand);
            mlUnlock(st);
        }
        if (qDepth) sheng_sched::recordMax(sheng_sched::MaxQueueDepth, qDepth);
        if (!desktopCand || (!headIsPureCursor && !headIsShowBarrier)) {
            shengNoteBypass(waiting, waiting.headSeq, waiting.reason);
            return pick;
        }

        if (!shengRequestDueNow(desktopCand, desktopValMach)) {
            // Desktop is intentionally future-timed; let the untimed cursor proceed without
            // claiming a competing fairness turn.
            shengNoteBypass(waiting, waiting.headSeq, waiting.reason);
            return pick;
        }

        if (shengUngrantedCursorBlocked(ungranted, waiting.timed)) {
            shengNoteBypass(waiting, waiting.headSeq, sheng_sched::RejOther);
            return pick;
        }

        pick.competingPair = true;
        // Chronological cursor predecessors (C1 / S1) and older mixed content+cursor swaps (M2)
        // may run on cursorTurn unless they just yielded on a fence or failed promotion.
        const bool chronoAllowedOnCursorTurn =
            candChronoCursor && desktopCandSeq != 0u && desktopCandSeq != ml->predecessorYieldSeq;
        if (!ml->cursorTurn || chronoAllowedOnCursorTurn) {
            pick.request = desktopCand;
            pick.promotedDesktop = true;
            pick.promotedPredecessor = candIsPredecessor;
            pick.promotedChronoCursor = candChronoCursor;
            if (candIsPredecessor) shengNoteBypass(waiting, desktopCandSeq, waiting.reason);
        } else {
            pick.request = pendingSwapRequest();
            pick.cursorYielded = true;
            shengNoteBypass(waiting, waiting.headSeq, sheng_sched::AllWords);
        }
#endif
        return pick;
    }

    void shengResetSchedOnCancelLocked() {
        if (!ml) return;
        ++ml->cancelGen;
        ml->latchCanceled = (latchRequest != nullptr || ml->claimedInFlight);
        ml->claimedInFlight = false;
        ml->claimedRequest = nullptr;
        ml->claimedCancelGen = 0;
        ml->claimedSlotMask = 0;
        ml->pendingCommitSeq = 0;
        ml->pendingCursorSeq = 0;
        ml->pendingCursorRunGen = 0;
        ml->pendingCursorActiveEpoch = 0;
        ml->pendingCancelGen = 0;
        ml->pendingSupersedeCount = 0;
        ml->desktopGrant = {};
        ml->predecessorYieldSeq = 0;
        ml->latchedCursorSeq = 0;
        ml->latchedCursorHideSeq = 0;
        ml->pendingCommitCursorSeq = 0;
        ml->pendingCommitTouchedCursor = false;
        ml->pendingCursorFolded = false;
        for (unsigned l = 0; l < native_dpu::kMaxLayers; ++l) {
            ml->fenceSlots[l] = -1;
            ml->fenceSerials[l] = 0u;
        }
        ml->fenceIdentityValid = false;
        ml->fenceRecoveryEpoch = 0u;
        ml->drainContinuationArmed = false;
        ml->pinDeferredDrain = false;
        ml->planCapacityDegraded = false;
        ml->cursorTurn = false;
        if (!ml->retireDepth) {
            ml->rekickDeferred = false;
            ml->unshownRetire = false;
            ml->drainBudgetRemaining = 0;
        }
        shengBreakCursorRunLocked();
    }

    // Checked DPU flip with atomic pre-MMIO ownership claim for ShengDpu9Backend.
    // Falls back to generic ops->presentWithBackground ONLY when the backend returns
    // Unsupported (e.g. non-DPU9 test backends). Never falls back or retires on NotClaimedRetry.
    ShengPresentResult flipLayersChecked(const native_dpu::LayerDesc *layers, uint32_t count,
                                         uint32_t background, const int *slots,
                                         const ValidatedPlan *plan, ShengClaimContext *claimCtx) {
        if (!backendActive || !layers || count > native_dpu::kMaxLayers)
            return ShengPresentResult::Failed;
        const NativeDpuBackendOps *ops = __atomic_load_n(&gDpuBackendOps, __ATOMIC_ACQUIRE);
        if (!ops || (!ops->present && !(nativeDpuBackendHasV2(ops) && ops->presentWithBackground)))
            return ShengPresentResult::Failed;
        bool anyActive = false;
        for (uint32_t i = 0; i < count; ++i)
            if (layers[i].active) { anyActive = true; break; }
        const auto fl = native_dpu::FetchLayout::fromLayers(layers, count, background);
        const bool redraw = ml && ml->needsWakeFrame && anyActive && !systemSleepingNow();
        const bool reuse = anyActive && hasBackendLayout && !redraw;
        const bool same = reuse && fl.matches(lastBackendLayout);
        if (!same && ops->canScanout && anyActive && !ops->canScanout(ops->context, layers, count)) {
            hasBackendLayout = false;
            return ShengPresentResult::Failed;
        }
        bool sameMappingVideoUpdate = false;
        if (plan && slots && ml) {
            for (unsigned i = 0; i < count; ++i) {
                if (layers[i].active && layers[i].video.enabled() &&
                    plan->layers[i].updated && slots[i] >= 0 && slots[i] == ml->shownSlots[i]) {
                    sameMappingVideoUpdate = true;
                    break;
                }
            }
        }
        const bool fastFlip = same || (!sameMappingVideoUpdate && reuse &&
            nativeDpuBackendHasV2(ops) && ops->presentWithBackground &&
            (ops->capabilities & native_dpu::kCapCursorPosition) &&
            (fl.cursorMovedFrom(lastBackendLayout, ml ? ml->cursorIndex() : 1u) ||
             ((ops->capabilities & native_dpu::kCapDedicatedCursor) &&
              shengVideoMotionMask(fl, lastBackendLayout))));
        for (unsigned i = 0; i < count; ++i) {
            if (!layers[i].active || !layers[i].video.enabled()) continue;
            if (!(ops->capabilities & native_dpu::kCapVideoCpuStore) ||
                !prepareVideo(ops, layers, count, slots, plan)) {
                hasBackendLayout = false;
                return ShengPresentResult::Failed;
            }
            break;
        }
        ShengPresentResult pres = ShengPresentResult::Unsupported;
        if (claimCtx && ml && ml->schedEnabled && &sheng_dpu9_present_checked) {
            if (!shengOnWorkLoopGate()) {
                sheng_sched::add(sheng_sched::OwnerReject);
                return ShengPresentResult::NotClaimedRetry;
            }
            using SelfT = decltype(this);
            auto trampoline = [](void *cookie) -> bool {
                auto *c = static_cast<ShengClaimContext *>(cookie);
                if (!c || !c->self) return false;
                return static_cast<SelfT>(c->self)->shengPreMmioClaimOwnerImpl(*c);
            };
            pres = sheng_dpu9_present_checked(ops, layers, count, background, fastFlip, nullptr,
                                              trampoline, claimCtx);
        }
        if (pres == ShengPresentResult::NotClaimedRetry) {
            sheng_sched::add(sheng_sched::OwnerReject);
            return ShengPresentResult::NotClaimedRetry;
        }
        if (pres == ShengPresentResult::Failed) {
            hasBackendLayout = false;
            return ShengPresentResult::Failed;
        }
        if (pres == ShengPresentResult::Unsupported) {
#if defined(NATIVE_LEGACY_MACOS) && NATIVE_LEGACY_MACOS
            // Non-DPU9 backend does not provide an atomic pre-MMIO claim boundary.
            // Cache unsupported provider to avoid repeated promotion retries; never splice a
            // promoted non-head request without an infallible submit.
            if (ml && ml->schedEnabled) {
                ml->checkedUnsupportedOps = ops;
                if (claimCtx && (claimCtx->allowPromote || claimCtx->target != pendingSwapRequest())) {
                    ml->cursorTurn = true;
                    sheng_sched::add(sheng_sched::OwnerReject);
                    return ShengPresentResult::NotClaimedRetry;
                }
            }
#endif
            const bool ok =
                (nativeDpuBackendHasV2(ops) && ops->presentWithBackground)
                ? ops->presentWithBackground(ops->context, layers, count, background, fastFlip, nullptr)
                : ops->present(ops->context, layers, count, fastFlip, nullptr);
            if (!ok) {
                hasBackendLayout = false;
                return ShengPresentResult::Failed;
            }
        }
        shownStride = (count > 0 && layers[0].active) ? layers[0].stride : 0u;
        lastBackendLayout = fl;
        hasBackendLayout = anyActive;
        if (ml) {
            ml->pendingWakeFrame = redraw;
            if (redraw) ml->needsWakeFrame = false;
            ml->wakeProvider = (redraw && (ops->capabilities & native_dpu::kCapWakeCounters)) ? ops : nullptr;
            ml->pendingWakeCounters = ml->wakeProvider ? native_dpu_wake_counters(ops) : 0ull;
        }
        if (gopHwVblank && &sheng_dpu_vblank_arm) sheng_dpu_vblank_arm(true);
        return ShengPresentResult::Submitted;
    }
