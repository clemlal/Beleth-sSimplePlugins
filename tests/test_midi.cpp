// SPDX-License-Identifier: MIT
// The MIDI effects, measured from the outside: what comes out, and when.
#include <map>
#include <set>

#include "bsp/core/tempo.hpp"
#include "check.hpp"
#include "rig.hpp"

using namespace bsp;
using namespace bsp::testing;

namespace {

using Moment = Rig::Moment;

std::vector<const PluginInfo*> noteEffects() {
    std::vector<const PluginInfo*> result;
    for (const PluginInfo* plugin : allPlugins())
        if (plugin->noteEffect) result.push_back(plugin);
    return result;
}

Moment on(int64_t time, int key, int velocity = 100, int channel = 0) {
    return {time, MidiMessage::noteOn(channel, key, velocity)};
}
Moment off(int64_t time, int key, int channel = 0) { return {time, MidiMessage::noteOff(channel, key)}; }

// A strict receiver: it notices notes that start twice, and knows what still sounds.
class Receiver {
public:
    void take(const std::vector<Moment>& moments) {
        for (const Moment& m : moments) {
            CHECK(m.time >= last_);
            last_ = m.time;
            const auto key = std::make_pair(m.message.channel(), static_cast<int>(m.message.data1));
            if (m.message.isNoteOn()) {
                doubles += sounding.count(key) > 0;
                sounding.insert(key);
            } else if (m.message.isNoteOff()) {
                sounding.erase(key);
            }
        }
    }
    std::set<std::pair<int, int>> sounding;
    int doubles = 0;

private:
    int64_t last_ = 0;
};

// Only the note starts: time and key.
std::vector<std::pair<int64_t, int>> starts(const std::vector<Moment>& moments) {
    std::vector<std::pair<int64_t, int>> result;
    for (const Moment& m : moments)
        if (m.message.isNoteOn()) result.emplace_back(m.time, m.message.data1);
    return result;
}

}  // namespace

TEST(midi_notes_never_hang) {
    std::mt19937 random(11);
    for (const PluginInfo* plugin : noteEffects())
        for (int round = 0; round < 20; ++round) {
            Rig rig(*plugin);
            rig.start();
            rig.tempo = 60.0 + random() % 200;
            Receiver receiver;
            std::set<std::pair<int, int>> down;
            for (int phrase = 0; phrase < 40; ++phrase) {
                // Turn some knobs, start or stop the song, and play for a while.
                for (const ParamInfo& p : plugin->params)
                    if (random() % 8 == 0) rig.params.set(p.id, p.fromNormalized((random() % 1001) / 1000.0));
                if (random() % 6 == 0) rig.playing = !rig.playing;
                if (random() % 12 == 0) rig.songStart = random() % 64;
                std::vector<Moment> in;
                int64_t time = rig.clock;
                for (int i = 0; i < 12; ++i) {
                    time += random() % 700;
                    const std::pair<int, int> key = {random() % 2, 30 + random() % 60};
                    if (down.erase(key) > 0) {
                        in.push_back(off(time, key.second, key.first));
                    } else {
                        in.push_back(on(time, key.second, 1 + random() % 127, key.first));
                        down.insert(key);
                    }
                }
                receiver.take(rig.play(in, 12 * 700, 1 + random() % 900));
            }
            std::vector<Moment> in;
            for (const auto& [channel, key] : down) in.push_back(off(rig.clock, key, channel));
            rig.playing = false;
            for (const char* keepsGoing : {"hold", "run"})
                if (rig.params.indexOf(keepsGoing) >= 0) rig.set(keepsGoing, 0.0);
            receiver.take(rig.play(in, 48000 * 100, 4096));
            if (!receiver.sounding.empty() || receiver.doubles > 0)
                std::printf("  %s: %zu hang, %d doubled\n", plugin->name.c_str(), receiver.sounding.size(),
                            receiver.doubles);
            CHECK(receiver.sounding.empty());
            CHECK(receiver.doubles == 0);
        }
}

TEST(midi_all_notes_off_works_at_once) {
    std::mt19937 random(3);
    for (const PluginInfo* plugin : noteEffects()) {
        if (plugin == &monitor::info()) continue;  // Passes everything on as it is.
        for (int round = 0; round < 20; ++round) {
            Rig rig(*plugin);
            for (const ParamInfo& p : plugin->params) rig.params.set(p.id, p.fromNormalized((random() % 101) / 100.0));
            rig.start();
            Receiver receiver;
            receiver.take(rig.play({on(0, 60), on(50, 64), on(90, 67)}, 30000));
            const int64_t stop = rig.clock + 100;
            // A sequence that runs with the song goes on by itself, so only this moment counts.
            for (const Moment& m : rig.play({{stop, MidiMessage::controller(0, 123, 0)}}, 101)) receiver.take({m});
            CHECK(receiver.sounding.empty());
        }
    }
}

TEST(midi_ignores_the_block_size) {
    for (const PluginInfo* plugin : noteEffects()) {
        const auto record = [plugin](uint32_t blockSize) {
            Rig rig(*plugin);
            for (const ParamInfo& p : plugin->params)
                rig.params.set(p.id, p.fromNormalized(p.key == "timing" || p.key == "strum" ? 0.5 : 0.3));
            for (const char* filter : {"lowest", "from_channel"})
                if (rig.params.indexOf(filter) >= 0) rig.set(filter, 0.0);
            if (rig.params.indexOf("highest") >= 0) rig.set("highest", 127.0);
            rig.start();
            rig.playing = true;
            return rig.play({on(100, 60), on(130, 65), on(2222, 70), off(30000, 60), off(40001, 65), off(50000, 70)},
                            96000, blockSize);
        };
        const std::vector<Moment> a = record(64), b = record(1000);
        CHECK(a.size() == b.size() && a.size() >= 6);
        for (size_t i = 0; i < std::min(a.size(), b.size()); ++i)
            CHECK(a[i].time == b[i].time && a[i].message.status == b[i].message.status &&
                  a[i].message.data1 == b[i].message.data1 && a[i].message.data2 == b[i].message.data2);
    }
}

TEST(midi_step_clock_survives_real_hosts) {
    // Song positions arrive rounded, tempo changes, and loops jump back. No step may be lost or doubled.
    std::mt19937 random(5);
    StepClock clock;
    std::vector<int64_t> played;
    AudioBlock block;
    block.playing = true;
    block.tempo = 133.7;
    double beat = 0.0;
    for (int i = 0; i < 4000; ++i) {
        block.frames = 1 + random() % 512;
        block.beat = beat + (static_cast<double>(random() % 2001) - 1000.0) * 1e-6;
        if (i % 500 == 499) block.tempo += 3.0;
        clock.run(block, 48000.0, 0.25, 0.6, true, [&](int64_t index, uint32_t frame, double) {
            CHECK(frame < block.frames);
            played.push_back(index);
        });
        beat += block.frames * block.tempo / 60.0 / 48000.0;
    }
    CHECK(played.size() > 100 && played.front() == 0);
    for (size_t i = 1; i < played.size(); ++i) CHECK(played[i] == played[i - 1] + 1);
    played.clear();
    block.frames = 256;
    block.beat = 8.0;  // The loop starts again.
    clock.run(block, 48000.0, 0.25, 0.6, true, [&](int64_t index, uint32_t frame, double) {
        CHECK(frame == 0);
        played.push_back(index);
    });
    CHECK(played.size() == 1 && played[0] == 32);
}

TEST(midi_notes_moves_and_filters) {
    Rig rig(notes::info());
    rig.set("octave", -1.0);
    rig.set("transpose", 3.0);
    rig.set("lowest", 50.0);
    rig.set("from_channel", 2.0);
    rig.set("to_channel", 10.0);
    rig.start();
    const auto out = rig.play({on(0, 60, 77, 1), on(5, 40, 77, 1), on(9, 60, 77, 0), off(50, 60, 1)}, 100);
    CHECK(out.size() == 2);
    CHECK(out[0].time == 0 && out[0].message.data1 == 51 && out[0].message.channel() == 9 &&
          out[0].message.data2 == 77);
    CHECK(out[1].time == 50 && out[1].message.isNoteOff() && out[1].message.data1 == 51);

    // Changing the transposition while a key is down must still release the right note.
    const auto start = rig.play({on(100, 60, 77, 1)}, 100);
    rig.set("transpose", 0.0);
    const auto end = rig.play({off(200, 60, 1)}, 100);
    CHECK(start.size() == 1 && end.size() == 1 && start[0].message.data1 == end[0].message.data1);
}

TEST(midi_chords_stay_in_key_as_described) {
    // The preset promises that major chords, moved down onto a scale, are the triads of that scale.
    for (const int root : {0, 3, 7}) {
        Rig chords(chord::info()), fit(notes::info());
        chords.load("Major");
        fit.load("Chords in key");
        fit.set("root", root);
        chords.start();
        fit.start();
        const int scale[] = {0, 2, 4, 5, 7, 9, 11, 12, 14, 16, 17};
        for (int degree = 0; degree < 7; ++degree) {
            const int64_t t = chords.clock;
            std::vector<int> keys;
            for (const auto& [time, key] : starts(fit.play(chords.play({on(t, 48 + root + scale[degree])}, 64), 64)))
                keys.push_back(key - 48 - root);
            fit.play(chords.play({off(t + 64, 48 + root + scale[degree])}, 64), 64);
            std::sort(keys.begin(), keys.end());
            CHECK((keys == std::vector<int>{scale[degree], scale[degree + 2], scale[degree + 4]}));
        }
    }
}

TEST(midi_velocity_shapes) {
    const auto through = [](Rig& rig, int velocity) {
        const auto out = rig.play({on(rig.clock, 60, velocity), off(rig.clock + 10, 60)}, 20);
        return out.empty() ? 0 : static_cast<int>(out[0].message.data2);
    };
    Rig plain(velocity::info());
    plain.start();
    for (int v = 1; v <= 127; ++v) CHECK(through(plain, v) == v);
    Rig same(velocity::info());
    same.load("All the same");
    same.start();
    CHECK(through(same, 3) == 100 && through(same, 127) == 100);
    Rig heavy(velocity::info());
    heavy.load("Heavy keyboard");
    heavy.start();
    CHECK(through(heavy, 40) > 50 && through(heavy, 127) == 127 && through(heavy, 1) == 1);

    // Random timing moves notes, but keeps their length.
    Rig human(velocity::info());
    human.set("timing", 20.0);
    human.start();
    std::set<int64_t> delays;
    for (int i = 0; i < 50; ++i) {
        const int64_t t = human.clock;
        const auto out = human.play({on(t, 60), off(t + 3000, 60)}, 6000);
        CHECK(out.size() == 2 && out[1].time - out[0].time == 3000);
        CHECK(out[0].time >= t && out[0].time <= t + 960);
        delays.insert(out[0].time - t);
    }
    CHECK(delays.size() > 30);
}

TEST(midi_chord_strums_in_time) {
    Rig rig(chord::info());
    rig.load("Guitar strum");
    rig.start();
    const auto notes = starts(rig.play({on(0, 40)}, 9600));
    const int strings[] = {40, 47, 52, 56, 59, 64};
    CHECK(notes.size() == 6);
    for (size_t i = 0; i < notes.size(); ++i)
        CHECK(notes[i].second == strings[i] && notes[i].first == static_cast<int64_t>(i) * 672);  // 14 ms
}

TEST(midi_arp_follows_the_grid) {
    Rig rig(arp::info());
    rig.set("octaves", 2.0);
    rig.set("length", 50.0);
    rig.start();
    rig.playing = true;
    // At 120 BPM a sixteenth lasts 6000 samples. The keys come late, so the first note waits for the next step.
    const auto out = rig.play({on(1000, 67), on(1100, 60), on(1200, 64)}, 6000 * 9);
    const auto notes = starts(out);
    const int expected[] = {60, 64, 67, 72, 76, 79, 60, 64};
    CHECK(notes.size() == 8);
    for (size_t i = 0; i < std::min<size_t>(8, notes.size()); ++i)
        CHECK(notes[i].second == expected[i] && notes[i].first == 6000 * static_cast<int64_t>(i + 1));
    CHECK(out[1].message.isNoteOff() && out[1].time == 9000);

    const auto pattern = [](const char* name, double swing) {
        Rig other(arp::info());
        other.set("pattern", name[0] == 'U' ? 2.0 : 1.0);
        other.set("swing", swing);
        other.start();
        return starts(other.play({on(500, 60), on(500, 64), on(500, 67)}, 6000 * 6));
    };
    // Without a running song it starts at once.
    const auto upDown = pattern("Up and down", 50.0), down = pattern("Down", 75.0);
    const int turning[] = {60, 64, 67, 64, 60, 64}, falling[] = {67, 64, 60, 67, 64, 60};
    CHECK(upDown.size() == 6 && down.size() == 6);
    for (size_t i = 0; i < 6; ++i) {
        CHECK(upDown[i].second == turning[i] && upDown[i].first == 500 + 6000 * static_cast<int64_t>(i));
        CHECK(down[i].second == falling[i]);
        CHECK(down[i].first == 500 + 6000 * static_cast<int64_t>(i) + (i % 2 == 1 ? 3000 : 0));  // 75 % swing
    }
}

TEST(midi_arp_hold) {
    Rig rig(arp::info());
    rig.set("hold", 1.0);
    rig.start();
    rig.play({on(0, 60), on(0, 64), off(100, 60), off(100, 64)}, 12000);
    CHECK(starts(rig.play({}, 24000)).size() == 4);
    const auto next = starts(rig.play({on(36000, 50), off(36100, 50)}, 24000));
    CHECK(next.size() == 4 && next[0].first == 36000);
    for (const auto& [time, key] : next) CHECK(key == 50);
    rig.set("hold", 0.0);
    CHECK(starts(rig.play({}, 24000)).empty());
}

TEST(midi_note_echo_repeats) {
    Rig rig(note_echo::info());
    rig.set("note", 2.0);  // 1/16
    rig.set("repeats", 3.0);
    rig.set("fade", 50.0);
    rig.set("pitch", 12.0);
    rig.start();
    const auto out = rig.play({on(10, 60, 80), off(1010, 60)}, 48000);
    CHECK(out.size() == 8);
    for (size_t i = 0; i < 4 && out.size() == 8; ++i) {
        const Moment &start = out[2 * i], &end = out[2 * i + 1];
        CHECK(start.time == 10 + 6000 * static_cast<int64_t>(i) && end.time == start.time + 1000);
        CHECK(start.message.data1 == 60 + 12 * i && start.message.data2 == 80 >> i);
    }
}

TEST(midi_steps_play_the_pattern) {
    Rig rig(steps::info());
    rig.load("Three against four");
    rig.set("run", 1.0);
    rig.start();
    rig.playing = true;
    rig.songStart = 4.0;  // The second bar.
    const auto out = rig.play({}, 96000);
    const auto notes = starts(out);
    const int64_t accents[] = {0, 3, 6, 9, 12, 14};
    CHECK(notes.size() == 6);
    for (size_t i = 0; i < std::min<size_t>(6, notes.size()); ++i)
        CHECK(notes[i].second == 36 && notes[i].first == 6000 * accents[i]);
    // One step held, then 60 % of a step.
    CHECK(out[1].message.isNoteOff() && out[1].time == 9600);

    Rig held(steps::info());
    held.set("step2_pitch", 7.0);
    held.set("count", 2.0);
    held.start();
    const auto played = held.play({on(700, 60), off(700 + 6000 * 3 + 100, 60)}, 48000);
    const auto keys = starts(played);
    CHECK(keys.size() == 4);
    for (size_t i = 0; i < std::min<size_t>(4, keys.size()); ++i)
        CHECK(keys[i].first == 700 + 6000 * static_cast<int64_t>(i) && keys[i].second == (i % 2 == 0 ? 60 : 67));
    CHECK(played.back().time == 700 + 6000 * 3 + 100);  // Letting go ends the note.
}

TEST(midi_control_speaks_only_when_needed) {
    Rig rig(control::info());
    rig.start();
    CHECK(rig.play({}, 1000).empty());
    rig.set("number1", 75.0);  // Controller 74.
    rig.set("value1", 33.0);
    rig.set("send_program", 1.0);
    rig.set("program", 5.0);
    rig.set("send_bank", 1.0);
    rig.set("bank_low", 3.0);
    rig.set("channel", 1.0);
    const auto out = rig.play({}, 5000, 128);
    CHECK(out.size() == 4);
    const MidiMessage expected[] = {MidiMessage::controller(1, 0, 0), MidiMessage::controller(1, 32, 3),
                                    MidiMessage::make(0xC0, 1, 4, 0), MidiMessage::controller(1, 74, 33)};
    for (size_t i = 0; i < std::min<size_t>(4, out.size()); ++i)
        CHECK(out[i].message.status == expected[i].status && out[i].message.data1 == expected[i].data1 &&
              out[i].message.data2 == expected[i].data2);
    rig.set("value1", 34.0);
    CHECK(rig.play({}, 1000).size() == 1);
    rig.set("send_bend", 1.0);
    rig.set("bend", 100.0);
    const auto bend = rig.play({}, 1000);
    CHECK(bend.size() == 1 && bend[0].message.data1 == 127 && bend[0].message.data2 == 127);
    rig.set("send_bend", 0.0);
    const auto centre = rig.play({}, 1000);
    CHECK(centre.size() == 1 && centre[0].message.data1 == 0 && centre[0].message.data2 == 64);
    // Said again after the song has stopped, because the instrument may have been reset.
    rig.playing = true;
    rig.play({}, 1000);
    rig.playing = false;
    CHECK(rig.play({}, 1000).size() == 4);
}

TEST(midi_monitor_passes_everything) {
    Rig rig(monitor::info());
    rig.start();
    const std::vector<Moment> in = {on(3, 60), {9, MidiMessage::controller(4, 7, 99)}, {9, {0xF8, 0, 0}}, off(700, 60)};
    const auto out = rig.play(in, 1000);
    CHECK(out.size() == in.size() && rig.telemetry.logPosition() == in.size());
    for (size_t i = 0; i < std::min(in.size(), out.size()); ++i)
        CHECK(out[i].time == in[i].time && out[i].message.status == in[i].message.status);
    CHECK(rig.telemetry.logged(1).message.data2 == 99);
}

int main(int argc, char** argv) { return check::runAll(argc, argv); }
