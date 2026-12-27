/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Exercise actual HAL property implementations without opening any audio device. */
#include <assert.h>
#include <limits.h>
#include <stdio.h>
#include "../../hal/ShengAudioPlugIn.c"

static unsigned storageReads, storageWrites, notifications;
static int storedMode;
static OSStatus changed(AudioServerPlugInHostRef h, AudioObjectID o, UInt32 n, const AudioObjectPropertyAddress *a) {
    (void)h; (void)o; (void)n; (void)a;
    notifications++;
    return 0;
}
static OSStatus copyStored(AudioServerPlugInHostRef h, CFStringRef key, CFPropertyListRef *out) {
    (void)h;
    assert(CFEqual(key, CFSTR("ShengEffectsMode")));
    storageReads++;
    *out = CFNumberCreate(NULL, kCFNumberIntType, &storedMode);
    return 0;
}
static OSStatus writeStored(AudioServerPlugInHostRef h, CFStringRef key, CFPropertyListRef value) {
    (void)h; (void)key; (void)value;
    storageWrites++;
    return 0;
}
static void assertBypassed(const AudioObjectPropertyAddress *a) {
    CFPropertyListRef out = NULL;
    UInt32 written = 0;
    assert(!GetPropertyData(NULL, kSpeakerDevice, 0, a, 0, NULL, sizeof out, &written, &out));
    assert(written == sizeof out && out && CFGetTypeID(out) == CFNumberGetTypeID());
    int read = -1;
    assert(CFNumberGetValue((CFNumberRef)out, kCFNumberIntType, &read) && read == 0);
    CFRelease(out);
}

int main(void) {
    AudioServerPlugInHostInterface host = {0};
    host.PropertiesChanged = changed;
    host.CopyFromStorage = copyStored;
    host.WriteToStorage = writeStored;
    AudioObjectPropertyAddress a = {SHENG_AUDIO_EFFECTS_PROPERTY, kAudioObjectPropertyScopeGlobal, 0};
    UInt32 size = 0, written = 0;
    Boolean settable = true;
    assert(HasProperty(NULL, kSpeakerDevice, 0, &a));
    assert(!IsPropertySettable(NULL, kSpeakerDevice, 0, &a, &settable) && !settable);
    assert(!GetPropertyDataSize(NULL, kSpeakerDevice, 0, &a, 0, NULL, &size) && size == sizeof(CFPropertyListRef));
    assertBypassed(&a);
    CFPropertyListRef out = NULL;
    assert(GetPropertyData(NULL, kSpeakerDevice, 0, &a, 0, NULL, sizeof out - 1, &written, &out) == kAudioHardwareBadPropertySizeError);

    // Pretend the service is already mapped: Initialize must never open a device,
    // restore any legacy stored mode (0..3), or preserve a stale shared mode.
    static uint64_t controlPage[4096 / sizeof(uint64_t)];
    gControl = (ShengAudioControl *)controlPage;
    gControl->volume_gain_q24 = 1u << 23;
    for (storedMode = 0; storedMode <= 3; ++storedMode) {
        gControl->effects_mode = 3;
        assert(!Initialize(NULL, &host));
        assert(storageReads == 0 && storageWrites == 0 && notifications == 0);
        assert(gControl->effects_mode == 0 && gControl->volume_gain_q24 == (1u << 23));
        assertBypassed(&a);
    }
    gControl->effects_mode = 2;
    assertBypassed(&a); // The compatibility getter cannot advertise external nonzero data.
    assert(!connectService() && gControl->effects_mode == 0);

    // Although advertised read-only, direct legacy zero writes are accepted as
    // no-ops. Nonzero modes cannot activate generic effects or claim Dolby success.
    const int modes[] = {0, 1, 2, 3, 4, -1, INT_MAX};
    for (unsigned i = 0; i < sizeof modes / sizeof modes[0]; ++i) {
        CFNumberRef value = CFNumberCreate(NULL, kCFNumberIntType, &modes[i]);
        assert(value);
        const OSStatus expected = modes[i] == 0 ? 0 : kAudioHardwareIllegalOperationError;
        assert(SetPropertyData(NULL, kSpeakerDevice, 0, &a, 0, NULL, sizeof value, &value) == expected);
        CFRelease(value);
        assert(gControl->effects_mode == 0);
        assertBypassed(&a);
    }
    const double fractions[] = {0.5, -0.5, NAN, INFINITY};
    for (unsigned i = 0; i < sizeof fractions / sizeof fractions[0]; ++i) {
        CFNumberRef value = CFNumberCreate(NULL, kCFNumberDoubleType, &fractions[i]);
        assert(value);
        assert(setProperty(kSpeakerDevice, &a, sizeof value, &value) == kAudioHardwareIllegalOperationError);
        CFRelease(value);
    }
    int64_t large = INT64_C(1) << 32;
    CFNumberRef value = CFNumberCreate(NULL, kCFNumberSInt64Type, &large);
    assert(value);
    assert(setProperty(kSpeakerDevice, &a, sizeof value, &value) == kAudioHardwareIllegalOperationError);
    CFRelease(value);
    out = CFSTR("invalid");
    assert(setProperty(kSpeakerDevice, &a, sizeof out, &out) == kAudioHardwareIllegalOperationError);
    out = kCFBooleanFalse;
    assert(setProperty(kSpeakerDevice, &a, sizeof out, &out) == kAudioHardwareIllegalOperationError);
    out = NULL;
    assert(setProperty(kSpeakerDevice, &a, sizeof out, &out) == kAudioHardwareIllegalOperationError);
    assert(setProperty(kSpeakerDevice, &a, 0, NULL) == kAudioHardwareBadPropertySizeError);
    assert(setProperty(kSpeakerDevice, &a, sizeof out, NULL) == kAudioHardwareBadPropertySizeError);
    assert(storageReads == 0 && storageWrites == 0 && notifications == 0);
    assert(gControl->effects_mode == 0 && gControl->volume_gain_q24 == (1u << 23));
    assertBypassed(&a);

    a.mSelector = kAudioObjectPropertyCustomPropertyInfoList;
    AudioServerPlugInCustomPropertyInfo custom = {0};
    assert(!propertyData(kSpeakerDevice, &a, 0, NULL, sizeof custom, &written, &custom));
    assert(written == sizeof custom && custom.mSelector == SHENG_AUDIO_EFFECTS_PROPERTY &&
           custom.mPropertyDataType == kAudioServerPlugInCustomPropertyDataTypeCFPropertyList &&
           custom.mQualifierDataType == kAudioServerPlugInCustomPropertyDataTypeNone);

    // Normal system volume remains writable, with its quiet curve and exact mute.
    a.mSelector = kAudioLevelControlPropertyDecibelRange;
    AudioValueRange range = {0};
    assert(!propertyData(kSpeakerVolume, &a, 0, NULL, sizeof range, &written, &range));
    assert(range.mMinimum == -72 && range.mMaximum == 0);
    a.mSelector = kAudioLevelControlPropertyScalarValue;
    assert(!IsPropertySettable(NULL, kSpeakerVolume, 0, &a, &settable) && settable);
    float volume = NAN;
    assert(setProperty(kSpeakerVolume, &a, sizeof volume, &volume) == kAudioHardwareIllegalOperationError);
    volume = 0;
    assert(!setProperty(kSpeakerVolume, &a, sizeof volume, &volume) && gain() == 0);
    volume = .0625f;
    assert(!setProperty(kSpeakerVolume, &a, sizeof volume, &volume));
    assert(fabsf(toDb(atomic_load(&gVolume)) + 40.0f) < .001f);
    assert(fabsf(gain() - powf(10.0f, -40.0f / 20.0f)) < 1e-7f);
    volume = 1;
    assert(!setProperty(kSpeakerVolume, &a, sizeof volume, &volume) && gain() == 1);
    a.mSelector = kAudioLevelControlPropertyDecibelValue;
    assert(!IsPropertySettable(NULL, kSpeakerVolume, 0, &a, &settable) && settable);
    volume = -72;
    assert(!setProperty(kSpeakerVolume, &a, sizeof volume, &volume) && gain() == 0);
    assert(notifications == 4 && storageReads == 0 && storageWrites == 0);
    // Every ordinary key step and quarter step uses the same HAL getters,
    // setters and conversions; none opens an audio device or plays a sample.
    float previousDb = -72;
    const float coarseDb[] = {-72,-40,-35,-30.5f,-26.5f,-22.5f,-19,-16,-13,-10.5f,-8.5f,-6.5f,-5,-3.5f,-2,-1,0};
    for (unsigned step = 0; step <= 64; ++step) {
        const float scalar = step / 64.0f;
        const unsigned lower = step / 4;
        const float expectedDb = step == 64 ? 0 : coarseDb[lower] + (coarseDb[lower+1]-coarseDb[lower])*(step%4)/4;
        a.mSelector = kAudioLevelControlPropertyScalarValue;
        assert(!setProperty(kSpeakerVolume, &a, sizeof scalar, &scalar));
        a.mSelector = kAudioLevelControlPropertyDecibelValue;
        float db = 0;
        assert(!propertyData(kSpeakerVolume, &a, 0, NULL, sizeof db, &written, &db));
        assert(fabsf(db - expectedDb) < .0001f && db >= previousDb);
        if (step > 4) assert(db - previousDb <= 1.2501f);
        if (step > 48) assert(db - previousDb <= 0.3751f);
        assert(gain() >= 0.0f && gain() <= 1.0f);
        assert(step ? fabsf(gain() - powf(10, db / 20)) < 1e-6f : gain() == 0);
        a.mSelector = kAudioLevelControlPropertyConvertDecibelsToScalar;
        assert(!propertyData(kSpeakerVolume, &a, 0, NULL, sizeof db, &written, &db));
        assert(fabsf(db - scalar) < .000001f);
        a.mSelector = kAudioLevelControlPropertyConvertScalarToDecibels;
        assert(!propertyData(kSpeakerVolume, &a, 0, NULL, sizeof db, &written, &db));
        assert(fabsf(db - expectedDb) < .0001f);
        previousDb = expectedDb;
    }
    // Spot-check key perceptual checkpoints (25%, 50%, 70%, 100%) and over-range clamp (no clipping > 1.0).
    {
        const struct { float scalar; float db; } pts[] = {
            {0.25f, -26.5f}, {0.50f, -13.0f}, {0.70f, -6.2f}, {1.00f, 0.0f}
        };
        for (unsigned i = 0; i < sizeof pts / sizeof pts[0]; ++i) {
            float v = pts[i].scalar;
            a.mSelector = kAudioLevelControlPropertyScalarValue;
            assert(!setProperty(kSpeakerVolume, &a, sizeof v, &v));
            float db = 0;
            a.mSelector = kAudioLevelControlPropertyDecibelValue;
            assert(!propertyData(kSpeakerVolume, &a, 0, NULL, sizeof db, &written, &db));
            assert(fabsf(db - pts[i].db) < .0002f);
            assert(fabsf(gain() - powf(10.0f, pts[i].db / 20.0f)) < 1e-5f && gain() <= 1.0f);
            float rt = db;
            a.mSelector = kAudioLevelControlPropertyConvertDecibelsToScalar;
            assert(!propertyData(kSpeakerVolume, &a, 0, NULL, sizeof rt, &written, &rt));
            assert(fabsf(rt - pts[i].scalar) < .00001f);
        }
        float over = 1.5f;
        a.mSelector = kAudioLevelControlPropertyScalarValue;
        assert(!setProperty(kSpeakerVolume, &a, sizeof over, &over));
        assert(atomic_load(&gVolume) == 1.0f && gain() == 1.0f);
    }

    // Native output mute control (kSpeakerMute): class, scope, element, settable boolean, shared gControl mute bit, zero gain while preserving gVolume.
    {
        AudioObjectID objs[8] = {0};
        AudioObjectPropertyAddress ca = {kAudioObjectPropertyControlList, kAudioObjectPropertyScopeOutput, kAudioObjectPropertyElementMain};
        assert(!propertyData(kSpeakerDevice, &ca, 0, NULL, sizeof objs, &written, objs));
        assert(written == 2 * sizeof(AudioObjectID) && objs[0] == kSpeakerVolume && objs[1] == kSpeakerMute);
        ca.mScope = kAudioObjectPropertyScopeGlobal;
        assert(!propertyData(kSpeakerDevice, &ca, 0, NULL, sizeof objs, &written, objs));
        assert(written == 2 * sizeof(AudioObjectID) && objs[0] == kSpeakerVolume && objs[1] == kSpeakerMute);
        ca.mSelector = kAudioObjectPropertyOwnedObjects;
        assert(!propertyData(kSpeakerDevice, &ca, 0, NULL, sizeof objs, &written, objs));
        assert(written == 3 * sizeof(AudioObjectID) && objs[0] == kSpeakerOutStream && objs[1] == kSpeakerVolume && objs[2] == kSpeakerMute);

        AudioObjectPropertyAddress ma = {kAudioObjectPropertyClass, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
        AudioClassID cid = 0;
        assert(!propertyData(kSpeakerMute, &ma, 0, NULL, sizeof cid, &written, &cid) && cid == kAudioMuteControlClassID);
        ma.mSelector = kAudioObjectPropertyBaseClass;
        assert(!propertyData(kSpeakerMute, &ma, 0, NULL, sizeof cid, &written, &cid) && cid == kAudioBooleanControlClassID);
        ma.mSelector = kAudioControlPropertyScope;
        AudioObjectPropertyScope sc = 0;
        assert(!propertyData(kSpeakerMute, &ma, 0, NULL, sizeof sc, &written, &sc) && sc == kAudioObjectPropertyScopeOutput);
        ma.mSelector = kAudioControlPropertyElement;
        AudioObjectPropertyElement el = 99;
        assert(!propertyData(kSpeakerMute, &ma, 0, NULL, sizeof el, &written, &el) && el == kAudioObjectPropertyElementMain);
        ma.mSelector = kAudioObjectPropertyCustomPropertyInfoList;
        assert(!propertyData(kSpeakerMute, &ma, 0, NULL, sizeof objs, &written, objs) && written == 0);

        ma.mSelector = kAudioBooleanControlPropertyValue;
        settable = false;
        assert(HasProperty(NULL, kSpeakerMute, 0, &ma));
        assert(!IsPropertySettable(NULL, kSpeakerMute, 0, &ma, &settable) && settable);
        UInt32 mv = 99;
        assert(!propertyData(kSpeakerMute, &ma, 0, NULL, sizeof mv, &written, &mv) && written == sizeof mv && mv == 0);
        assert(!(gControl->state & kShengAudioOutputMuted));
        assert(gain() == 1.0f);

        const unsigned notifBefore = notifications;
        mv = 1;
        assert(!SetPropertyData(NULL, kSpeakerMute, 0, &ma, 0, NULL, sizeof mv, &mv));
        assert(notifications == notifBefore + 1);
        assert((gControl->state & kShengAudioOutputMuted) != 0u);
        assert(gain() == 0.0f && atomic_load(&gVolume) == 1.0f);
        assert(!propertyData(kSpeakerMute, &ma, 0, NULL, sizeof mv, &written, &mv) && mv == 1);

        // Idempotent mute write emits no duplicate notification.
        mv = 2;
        assert(!SetPropertyData(NULL, kSpeakerMute, 0, &ma, 0, NULL, sizeof mv, &mv));
        assert(notifications == notifBefore + 1 && (gControl->state & kShengAudioOutputMuted));

        // Unmute restores gain cleanly without altering volume slider.
        mv = 0;
        assert(!SetPropertyData(NULL, kSpeakerMute, 0, &ma, 0, NULL, sizeof mv, &mv));
        assert(notifications == notifBefore + 2);
        assert(!(gControl->state & kShengAudioOutputMuted));
        assert(gain() == 1.0f);
        assert(SetPropertyData(NULL, kSpeakerMute, 0, &ma, 0, NULL, sizeof(UInt32) - 1, &mv) == kAudioHardwareBadPropertySizeError);
    }
    // Split devices: Microphone is input-only and lists its own input stream and volume control.
    {
        AudioObjectID objs[8] = {0};
        AudioObjectPropertyAddress ca = {kAudioObjectPropertyControlList, kAudioObjectPropertyScopeInput, kAudioObjectPropertyElementMain};
        assert(!propertyData(kMicDevice, &ca, 0, NULL, sizeof objs, &written, objs));
        assert(written == sizeof(AudioObjectID) && objs[0] == kMicVolume);
        ca.mSelector = kAudioObjectPropertyOwnedObjects;
        assert(!propertyData(kMicDevice, &ca, 0, NULL, sizeof objs, &written, objs));
        assert(written == 2 * sizeof(AudioObjectID) && objs[0] == kMicInStream && objs[1] == kMicVolume);
        ca.mSelector = kAudioDevicePropertyStreams;
        assert(!propertyData(kMicDevice, &ca, 0, NULL, sizeof objs, &written, objs));
        assert(written == sizeof(AudioObjectID) && objs[0] == kMicInStream);
        ca.mScope = kAudioObjectPropertyScopeOutput;
        ca.mSelector = kAudioObjectPropertyOwnedObjects;
        assert(!propertyData(kMicDevice, &ca, 0, NULL, sizeof objs, &written, objs));
        assert(written == 0);
        AudioObjectPropertyAddress ua = {kAudioDevicePropertyDeviceUID, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
        CFStringRef uid = NULL;
        assert(!propertyData(kMicDevice, &ua, 0, NULL, sizeof uid, &written, &uid));
        assert(written == sizeof uid && uid && CFEqual(uid, CFSTR(kMicUID)));
        ua.mSelector = kAudioDevicePropertyTransportType;
        UInt32 tp = 0;
        assert(!propertyData(kMicDevice, &ua, 0, NULL, sizeof tp, &written, &tp));
#if TARGET_OS_OSX
        assert(written == sizeof tp && tp == kAudioDeviceTransportTypeBuiltIn);
#else
        assert(written == sizeof tp && tp == kAudioDeviceTransportTypeThunderbolt);
#endif
        AudioObjectID devs[2] = {0};
        AudioObjectPropertyAddress pa = {kAudioPlugInPropertyDeviceList, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
        assert(!propertyData(kPlugIn, &pa, 0, NULL, sizeof devs, &written, devs));
        assert(written == sizeof devs && devs[0] == kSpeakerDevice && devs[1] == kMicDevice);
    }
    puts("PASS actual HAL retired xseq read-only CFNumber 0, zero-write compatibility, nonzero/malformed rejection, stored modes 0..3 ignored without storage/notifications, -72 dB system volume, native mute control, split Built-in Speaker/Microphone devices and exact mute; no device opened");
}
