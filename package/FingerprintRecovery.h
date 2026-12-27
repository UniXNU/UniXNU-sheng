// SPDX-License-Identifier: BSD-2-Clause-Patent
// Serialized by cmdLock. Only the worker may start a new provider generation.
struct FpRecovery {
    enum Phase : uint32_t { Healthy, Queued, Loading, Offline };
    Phase phase;
    uint32_t retired, failures, attempts, completed, firstCommand, firstResult;
    bool hadKey, switching;
    uint64_t lastSwitch;
    uint64_t due, window;
    unsigned budgetUsed;

    static constexpr uint32_t defunct = (uint32_t)-90; // QTEE_ERR_DEFUNCT
    bool blocked() const { return phase != Healthy; }

    void invalidate(ShengFpState &s, uint32_t &object, uint32_t command,
                    uint32_t result, uint64_t now)
    {
        if (!object) return;
        if (phase == Healthy) hadKey = s.auth_key_synced != 0;
        retired = object;
        object = 0;
        s.qsee_ta_obj = 0;
        s.auth_key_synced = 0;
        s.key_error = ENXIO;
        s.bio_state = ShengFpBioFailed;
        s.ta_bio_rc = (int32_t)result;
        s.qsee_stage = -6;
        if (result == defunct) {
            if (!failures++) { firstCommand = command; firstResult = result; }
        }
        if (phase != Loading) {
            phase = Queued;
            due = now + 100;
        }
    }

    bool start(uint64_t now, bool busy)
    {
        if (phase != Queued || busy || now < due) return false;
        if (!budgetUsed || now - window >= 60000) { window = now; budgetUsed = 0; }
        if (!switching) {
            if (budgetUsed >= 2) { phase = Offline; return false; }
            ++budgetUsed;
        }
        ++attempts;
        phase = Loading;
        return true;
    }

    void finish(bool ready, uint64_t now)
    {
        switching = false;
        if (ready) { ++completed; phase = Healthy; return; }
        phase = budgetUsed < 2 ? Queued : Offline;
        due = now + 2000;
    }
};
