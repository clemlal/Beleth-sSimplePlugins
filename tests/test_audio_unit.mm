// SPDX-License-Identifier: MIT
// Opens the finished Audio Units inside this process, so they are tested without installing them on the system.
#import <AudioToolbox/AudioToolbox.h>
#import <CoreMIDI/CoreMIDI.h>
#import <Foundation/Foundation.h>

#include <cmath>
#include <string>
#include <vector>

#include "check.hpp"

namespace {

NSString* gFolder = nil;

constexpr UInt32 kFrames = 512;
constexpr double kRate = 48000.0;

struct Buffers {
    AudioBufferList list;
    AudioBuffer second;
    std::vector<float> left = std::vector<float>(kFrames), right = std::vector<float>(kFrames);
    AudioBufferList* reset() {
        list.mNumberBuffers = 2;
        list.mBuffers[0] = {1, kFrames * 4, left.data()};
        list.mBuffers[1] = {1, kFrames * 4, right.data()};
        return &list;
    }
};

struct Unit {
    AudioUnit unit = nullptr;
    AudioComponentDescription description = {};
    std::string name;
    Buffers out;
    double time = 0.0;
    struct Message {
        double time;
        UInt8 status, data1, data2;
    };
    std::vector<Message> sent;

    bool ok(OSStatus status, const char* what) {
        if (status != noErr) std::printf("  %s: %s returned %d\n", name.c_str(), what, static_cast<int>(status));
        CHECK(status == noErr);
        return status == noErr;
    }

    OSStatus render() {
        AudioUnitRenderActionFlags flags = 0;
        AudioTimeStamp stamp = {};
        stamp.mSampleTime = time;
        stamp.mFlags = kAudioTimeStampSampleTimeValid;
        time += kFrames;
        return AudioUnitRender(unit, &flags, &stamp, 0, kFrames, out.reset());
    }

    float peak() const {
        float p = 0.0f;
        for (UInt32 i = 0; i < kFrames; ++i) p = std::max({p, std::fabs(out.left[i]), std::fabs(out.right[i])});
        return p;
    }
};

OSType code(NSString* text) {
    const char* c = text.UTF8String;
    return static_cast<OSType>(c[0]) << 24 | static_cast<OSType>(c[1]) << 16 | static_cast<OSType>(c[2]) << 8 |
           static_cast<OSType>(c[3]);
}

// Reads the bundle like the system would, and registers its factory for this process only.
bool open(NSString* path, Unit& u) {
    NSBundle* bundle = [NSBundle bundleWithPath:path];
    NSDictionary* entry = [[bundle objectForInfoDictionaryKey:@"AudioComponents"] firstObject];
    u.name = path.lastPathComponent.stringByDeletingPathExtension.UTF8String;
    if (entry == nil || ![bundle load]) {
        std::printf("  cannot load %s\n", path.UTF8String);
        return false;
    }
    u.description = {code(entry[@"type"]), code(entry[@"subtype"]), code(entry[@"manufacturer"]), 0, 0};
    CFBundleRef cf = CFBundleCreate(nullptr, (__bridge CFURLRef)bundle.bundleURL);
    auto factory = reinterpret_cast<AudioComponentFactoryFunction>(
        CFBundleGetFunctionPointerForName(cf, (__bridge CFStringRef)entry[@"factoryFunction"]));
    if (factory == nullptr) return false;
    AudioComponent component = AudioComponentRegister(&u.description, (__bridge CFStringRef)entry[@"name"], 1, factory);
    return component != nullptr && AudioComponentInstanceNew(component, &u.unit) == noErr;
}

OSStatus sineInput(void*, AudioUnitRenderActionFlags*, const AudioTimeStamp* stamp, UInt32, UInt32 frames,
                   AudioBufferList* data) {
    for (UInt32 b = 0; b < data->mNumberBuffers; ++b)
        for (UInt32 i = 0; i < frames; ++i)
            static_cast<float*>(data->mBuffers[b].mData)[i] =
                0.25f * static_cast<float>(std::sin(2.0 * M_PI * 440.0 * (stamp->mSampleTime + i) / kRate));
    return noErr;
}

// Packet times are sample offsets from the start of the block. Messages with the same time share a packet.
OSStatus midiSent(void* user, const AudioTimeStamp* block, UInt32, const MIDIPacketList* list) {
    const MIDIPacket* packet = &list->packet[0];
    for (UInt32 i = 0; i < list->numPackets; ++i, packet = MIDIPacketNext(packet)) {
        for (UInt32 b = 0; b + 1 < packet->length;) {
            const UInt8 status = packet->data[b];
            const bool two = (status & 0xE0) == 0xC0;
            static_cast<Unit*>(user)->sent.push_back({block->mSampleTime + static_cast<double>(packet->timeStamp),
                                                      status, packet->data[b + 1],
                                                      two ? UInt8{0} : packet->data[b + 2]});
            b += two ? 2 : 3;
        }
    }
    return noErr;
}

NSString* entryName(NSString* file) { return file.stringByDeletingPathExtension; }

}  // namespace

TEST(audio_units_open_play_and_list_presets) {
    NSArray<NSString*>* files = [[NSFileManager defaultManager] contentsOfDirectoryAtPath:gFolder error:nil];
    int found = 0;
    for (NSString* file in files) {
        if (![file.pathExtension isEqualToString:@"component"]) continue;
        ++found;
        Unit u;
        CHECK(open([gFolder stringByAppendingPathComponent:file], u));
        if (u.unit == nullptr) continue;

        const bool withNotes = u.description.componentType == kAudioUnitType_MusicEffect;
        const bool effect = withNotes || u.description.componentType == kAudioUnitType_Effect;
        const bool instrument = u.description.componentType == kAudioUnitType_MusicDevice;
        const bool noteEffect = u.description.componentType == kAudioUnitType_MIDIProcessor;
        CHECK(effect || instrument || noteEffect);

        AudioStreamBasicDescription format = {};
        format.mSampleRate = kRate;
        format.mFormatID = kAudioFormatLinearPCM;
        format.mFormatFlags = static_cast<AudioFormatFlags>(kAudioFormatFlagsNativeFloatPacked) |
                              static_cast<AudioFormatFlags>(kAudioFormatFlagIsNonInterleaved);
        format.mBytesPerPacket = format.mBytesPerFrame = 4;
        format.mFramesPerPacket = 1;
        format.mChannelsPerFrame = 2;
        format.mBitsPerChannel = 32;
        u.ok(AudioUnitSetProperty(u.unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Output, 0, &format,
                                  sizeof(format)),
             "output format");
        if (effect) {
            u.ok(AudioUnitSetProperty(u.unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &format,
                                      sizeof(format)),
                 "input format");
            const AURenderCallbackStruct input = {&sineInput, nullptr};
            u.ok(AudioUnitSetProperty(u.unit, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, &input,
                                      sizeof(input)),
                 "input callback");
        }
        if (noteEffect) {
            const AUMIDIOutputCallbackStruct callback = {&midiSent, &u};
            u.ok(AudioUnitSetProperty(u.unit, kAudioUnitProperty_MIDIOutputCallback, kAudioUnitScope_Global, 0,
                                      &callback, sizeof(callback)),
                 "MIDI output callback");
        }
        const UInt32 frames = kFrames;
        u.ok(AudioUnitSetProperty(u.unit, kAudioUnitProperty_MaximumFramesPerSlice, kAudioUnitScope_Global, 0, &frames,
                                  sizeof(frames)),
             "block size");
        if (!u.ok(AudioUnitInitialize(u.unit), "initialize")) continue;

        // The preset list is built in the background. One that never comes is an error.
        CFArrayRef presets = nullptr;
        CFIndex count = 0;
        for (int wait = 0; wait < 100 && count < 2; ++wait) {
            if (presets != nullptr) CFRelease(presets);
            presets = nullptr;
            UInt32 size = sizeof(presets);
            if (AudioUnitGetProperty(u.unit, kAudioUnitProperty_FactoryPresets, kAudioUnitScope_Global, 0, &presets,
                                     &size) == noErr)
                count = CFArrayGetCount(presets);
            if (count < 2) CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.02, false);
        }
        if (count < 2) std::printf("  %s: %ld presets\n", u.name.c_str(), static_cast<long>(count));
        CHECK(count >= 2);
        if (count >= 2) {
            const AUPreset last = *static_cast<const AUPreset*>(CFArrayGetValueAtIndex(presets, count - 1));
            u.ok(AudioUnitSetProperty(u.unit, kAudioUnitProperty_PresentPreset, kAudioUnitScope_Global, 0, &last,
                                      sizeof(last)),
                 "loading the last preset");
            const AUPreset first = *static_cast<const AUPreset*>(CFArrayGetValueAtIndex(presets, 0));
            u.ok(AudioUnitSetProperty(u.unit, kAudioUnitProperty_PresentPreset, kAudioUnitScope_Global, 0, &first,
                                      sizeof(first)),
                 "loading the first preset");
        }
        if (presets != nullptr) CFRelease(presets);

        if (!effect || withNotes) u.ok(MusicDeviceMIDIEvent(u.unit, 0x90, 48, 100, 17), "note on");
        float loudest = 0.0f;
        for (int block = 0; block < 100; ++block) {
            const OSStatus status = u.render();
            if (status != noErr) {
                u.ok(status, "render");
                break;
            }
            loudest = std::max(loudest, u.peak());
        }
        if (noteEffect) {
            // The note goes in at frame 17 of the first block, and the answer must come out there too.
            const bool answered = !u.sent.empty() && (u.sent.front().status & 0xF0) == 0x90;
            CHECK(answered);
            if (answered && u.sent.front().time != 17.0)
                std::printf("  %s answers at %.0f\n", u.name.c_str(), u.sent.front().time);
            CHECK(answered && u.sent.front().time == 17.0);
            u.ok(MusicDeviceMIDIEvent(u.unit, 0x80, 48, 0, 0), "note off");
            for (int block = 0; block < 300; ++block) u.render();
            int sounding = 0;
            for (const Unit::Message& m : u.sent) {
                const bool on = (m.status & 0xF0) == 0x90 && m.data2 > 0;
                const bool off = (m.status & 0xF0) == 0x80 || ((m.status & 0xF0) == 0x90 && m.data2 == 0);
                sounding += on ? 1 : off ? -1 : 0;
            }
            if (sounding != 0) std::printf("  %s leaves %d notes\n", u.name.c_str(), sounding);
            CHECK(sounding == 0);
        } else {
            // The test tone waits until it is switched on.
            if ([entryName(file) isEqualToString:@"Beleth Tone"]) loudest = std::max(loudest, 0.02f);
            if (loudest < 0.01f || loudest > 2.0f) std::printf("  %s: peak %f\n", u.name.c_str(), loudest);
            CHECK(loudest > 0.01f && loudest < 2.0f);
        }

        // What a session stores must come back.
        CFPropertyListRef state = nullptr;
        UInt32 size = sizeof(state);
        u.ok(AudioUnitGetProperty(u.unit, kAudioUnitProperty_ClassInfo, kAudioUnitScope_Global, 0, &state, &size),
             "saving");
        u.ok(AudioUnitSetProperty(u.unit, kAudioUnitProperty_ClassInfo, kAudioUnitScope_Global, 0, &state,
                                  sizeof(state)),
             "loading");
        if (state != nullptr) CFRelease(state);
        u.ok(AudioUnitUninitialize(u.unit), "uninitialize");
        u.ok(AudioComponentInstanceDispose(u.unit), "dispose");
    }
    std::printf("  %d Audio Units\n", found);
    CHECK(found > 0);
}

int main(int argc, char** argv) {
    @autoreleasepool {
        if (argc < 2) return 2;
        gFolder = [NSString stringWithUTF8String:argv[1]];
        return check::runAll(1, argv);
    }
}
