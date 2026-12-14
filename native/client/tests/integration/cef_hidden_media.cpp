// SPDX-License-Identifier: MIT
// Media, recording and several sinks on hidden pages against the real engine
// (`hide_background_pages`, page/visibility.cc). A hidden page is hidden as a
// Chrome background tab is; what Chromium then does to its media is
// Chromium's own policy, which this case pins down:
//
// - a tab playing sound hides, as a Chrome background tab does, and its
//   sound keeps playing at full speed, alone or with video. The engine takes
//   a page's sound (CEF's loopback capture, which mutes the page and keeps it
//   drawn) only for a recording or stream that asks for it;
// - CEF starts taking a page's sound only when the page starts making it, so
//   such a recording gets sound that starts after it and none of a sound
//   already playing; a page whose sound was taken stays drawn while that
//   sound lasts, and hides once it stops. Both are pinned so a change is seen;
// - a muted, video-only player hides like any page, runs no animation
//   frames, and plays again once its tab is shown (what Chromium did to it
//   while hidden is reported, not asserted);
// - a recording started on a hidden page wakes it and records what the page
//   shows now, not the picture from before it hid;
// - a page with two sinks (a frame subscriber and a recording) stays drawn
//   when one of them leaves, and hides once the grace after the last ends.
//
// This is the case cpp.hidden-media of tests/cef. It needs FFmpeg
// (SUITECUT_FFMPEG) to make its media and to record. Its media plays at 1%
// volume, which Chromium still counts as sound; --mute-audio would make
// Chromium treat every tab as silent.
//
// usage: suitecut-native-cef_hidden_media ENGINE OUT_DIR
// Writes OUT_DIR/results.json, with what Chromium did under "metrics".
#include "hidden_pages_support.hpp"
#include "suitecut/image.hpp"
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <thread>
using namespace hidden_pages;
namespace fs = std::filesystem;

namespace {
Report report;
void check(bool condition, const std::string& what, const Json& detail = nullptr) {
  report.check(condition, what, detail);
}
std::string quoted(const std::string& text) { return "'" + text + "'"; }
void run(const std::string& command) {
  if (std::system(command.c_str()) != 0) throw std::runtime_error("Failed: " + command);
}
std::vector<std::uint8_t> bytes_of(const fs::path& file) {
  std::ifstream in(file, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// A page playing `media`: logs the media's time and pause state with each
// visibility change.
// `autoplay` false leaves it paused until the test calls play().
std::string media_page(const std::string& title, const std::string& tag, const std::string& file,
                       bool muted, bool autoplay = true) {
  return page_html(
      title,
      "window.media=document.querySelector('#media');media.volume=0.01;"
      "window.extraLog=()=>({time:media.currentTime,paused:media.paused});"
      "window.play=()=>media.play().then(()=>window.playing=true,e=>window.playError=String(e));" +
          std::string(autoplay ? "play();" : ""),
      "<" + tag + " id=media src=\"" + file + "\" loop" + (muted ? " muted" : "") +
          " playsinline></" + tag + ">");
}
}  // namespace

int main(int argc, char** argv) {
  if (argc != 3) return 2;
  const std::string engine = argv[1];
  const auto out = fs::absolute(argv[2]);
  fs::create_directories(out);
  const char* ffmpeg_env = std::getenv("SUITECUT_FFMPEG");
  const std::string ffmpeg = ffmpeg_env && *ffmpeg_env ? ffmpeg_env : "ffmpeg";
  const auto pages = out / "pages";
  try {
    // A minute of each, so no player wraps around while its tab is hidden.
    fs::create_directories(pages);
    const auto quiet = " -hide_banner -loglevel error -y ";
    run(quoted(ffmpeg) + quiet + "-f lavfi -i testsrc=size=320x240:rate=15 -t 60 " +
        "-c:v libvpx-vp9 -deadline realtime -cpu-used 8 -b:v 150k " +
        quoted((pages / "video.webm").string()));
    run(quoted(ffmpeg) + quiet + "-f lavfi -i sine=frequency=440:duration=60 -c:a libopus " +
        quoted((pages / "audio.webm").string()));
    run(quoted(ffmpeg) + quiet + "-f lavfi -i testsrc=size=320x240:rate=15 " +
        "-f lavfi -i sine=frequency=330 -t 60 -c:v libvpx-vp9 -deadline realtime " +
        "-cpu-used 8 -b:v 150k -c:a libopus " + quoted((pages / "both.webm").string()));
    const auto write = [&](const char* name, const std::string& html) {
      std::ofstream(pages / name) << html;
      return "file://" + (pages / name).string();
    };
    const auto audio_url = write("audio.html", media_page("audio", "audio", "audio.webm", false));
    const auto both_url = write("both.html", media_page("both", "video", "both.webm", false));
    const auto video_url = write("video.html", media_page("video", "video", "video.webm", true));
    const auto plain_url = write("plain.html", page_html("plain"));
    const auto quiet_url =
        write("quiet.html", media_page("quiet", "audio", "audio.webm", false, false));

    suitecut::LaunchOptions options;
    options.executable = engine;
    options.width = 640;
    options.height = 480;
    options.hide_background_pages = true;
    // Media starts with no user gesture, as an embedding app launches the engine.
    options.arguments = {"--autoplay-policy=no-user-gesture-required"};
    auto browser = suitecut::Browser::launch(options);
    Pump pump(browser);
    const auto open = [&](const std::string& url) {
      auto page = browser.new_page();
      page.set_timeout(15s);
      page.navigate(url);
      return page;
    };

    // Phase A.
    auto audio = open(audio_url);
    auto both = open(both_url);
    auto video = open(video_url);
    auto recorded = open(plain_url);
    auto two_sinks = open(plain_url);
    auto sound_after = open(quiet_url);   // starts its sound once recorded
    auto sound_before = open(audio_url);  // already playing when recorded
    std::map<int, std::pair<double, double>> started;  // page: media time, page time
    for (auto* page : {&audio, &both, &video, &sound_before}) {
      const auto playing = page->wait_for_function("window.playing||window.playError||false");
      check(playing == Json(true), "media plays before its tab hides", playing);
      const auto at = page->evaluate("[media.currentTime,performance.now()]");
      started[page->id()] = {at.as_array().at(0).as_double(), at.as_array().at(1).as_double()};
    }
    const auto recording = [&](suitecut::Page& page, const fs::path& file, bool sound = false) {
      return page.command("recording", Json{{"action", "start"},
                                            {"ffmpegPath", ffmpeg},
                                            {"outputPath", file.string()},
                                            {"framesPerSecond", 30},
                                            {"width", 640},
                                            {"height", 480},
                                            {"audio", sound}});
    };
    // Finishing a long recording with sound can take a while on a busy machine.
    const auto stop = [](suitecut::Page& page, const Json& started) {
      page.set_timeout(60s);
      const auto began = Clock::now();
      auto result =
          page.command("recording", Json{{"action", "stop"}, {"recordingId", started.at("id")}});
      page.set_timeout(15s);
      result["stopMs"] = std::chrono::duration<double, std::milli>(Clock::now() - began).count();
      return result;
    };
    // Recordings that ask for sound: one page starts its sound after, one
    // was already playing.
    const auto take_after = recording(sound_after, out / "sound-after.webm", true);
    const auto take_before = recording(sound_before, out / "sound-before.webm", true);
    sound_after.evaluate("play(),0");
    const auto playing = sound_after.wait_for_function("window.playing||window.playError||false");
    check(playing == Json(true), "a page starts its sound while recorded", playing);
    // Two sinks; the subscriber leaves at once and the recording stays.
    two_sinks.subscribe_frames(true);
    const auto long_take = recording(two_sinks, out / "two-sinks.webm");
    two_sinks.subscribe_frames(false);

    pump.run(kHidden);

    // Phase B: what became of each player while nothing showed its tab.
    const auto audible = [&](suitecut::Page& page, const char* name) {
      const auto log = read_log(page, ",time:media.currentTime,paused:media.paused");
      const auto [media0, page0] = started.at(page.id());
      const double rate =
          (log.number("time") - media0) / ((log.number("now") - page0) / 1000);
      report.metric(std::string(name) + "Unseen",
                    Json{{"hid", log.count() > 0}, {"mediaRate", rate}, {"events", log.events}});
      check(states(log, {"hidden", "visible"}),
            std::string("a tab playing sound (") + name + ") hides", log.events);
      check(log.at(1, "rafs") - log.at(0, "rafs") <= 1,
            std::string("no animation frame ran while it was hidden (") + name + ")");
      check(rate > 0.9 && log.page.at("paused") == Json(false),
            std::string("its sound kept playing at full speed (") + name + ")", rate);
      // Chrome spares a tab playing sound from timer throttling.
      const double hidden_s = (log.at(1, "at") - log.at(0, "at")) / 1000;
      const double ticks = (log.at(1, "ticks") - log.at(0, "ticks")) / hidden_s;
      report.metric(std::string(name) + "TimerTicksPerSecondHidden", ticks);
      check(ticks > 5, std::string("and its timers were not throttled (") + name + ")", ticks);
    };
    audible(audio, "audio");
    audible(both, "audioAndVideo");
    {
      const auto log = read_log(video);
      check(states(log, {"hidden", "visible"}), "a tab playing muted video hides", log.events);
      const double wall = (log.at(1, "at") - log.at(0, "at")) / 1000;
      report.metric("mutedVideoWhileHidden",
                    Json{{"hiddenSeconds", wall},
                         {"mediaSeconds", log.at(1, "time") - log.at(0, "time")},
                         {"pausedWhenHidden", log.events.as_array().at(0).at("paused")},
                         {"pausedWhenShown", log.events.as_array().at(1).at("paused")}});
      check(log.at(1, "rafs") - log.at(0, "rafs") <= 1,
            "no animation frame ran in the hidden video tab");
      const double before = video.evaluate("media.currentTime").as_double();
      std::this_thread::sleep_for(1500ms);
      const double after = video.evaluate("media.currentTime").as_double();
      report.metric("mutedVideoAfterShowing", Json{{"advancedSeconds", after - before}});
      check(after - before > 1, "a muted video plays again once its tab is shown",
            after - before);
    }

    // A recording started on a hidden page.
    {
      const auto file = out / "hidden-start.webm";
      const auto started = recording(recorded, file);
      std::this_thread::sleep_for(3s);
      const auto result = stop(recorded, started);
      report.metric("recordingFromHiddenPage", result);
      check(result.at("failure").as_string().empty() &&
                result.at("outputFrames").as_double() >= 30,
            "a recording started on a hidden page records it", result);
      const auto still = out / "hidden-start-last.png";
      run(quoted(ffmpeg) + quiet + "-sseof -0.5 -i " + quoted(file.string()) +
          " -frames:v 1 -update 1 " + quoted(still.string()));
      const auto image = suitecut::decode_png(bytes_of(still));
      const auto at =
          (static_cast<std::size_t>(image.height / 2) * image.width + image.width / 2) * 4;
      const Rgb pixel{image.rgba.at(at), image.rgba.at(at + 1), image.rgba.at(at + 2)};
      report.metric("recordedPixel", Json::array{pixel.r, pixel.g, pixel.b});
      check(is_blue(pixel), "it records what the page drew while hidden, not an old picture");
      check(states(read_log(recorded), {"hidden", "visible"}),
            "the recording woke the page it records");
    }

    // Sound a recording asked for.
    double sound_after_stopped = 0;
    {
      const auto took = stop(sound_after, take_after);
      const auto missed = stop(sound_before, take_before);
      report.metric("soundStartedWhileRecorded", took);
      report.metric("soundPlayingBeforeRecording", missed);
      check(took.at("failure").as_string().empty() &&
                took.at("audioInputFrames").as_double() > 48000 * 20,
            "a recording that asks for sound records sound the page starts after it", took);
      check(missed.at("failure").as_string().empty() &&
                missed.at("audioInputFrames").as_double() == 0,
            "and none of a sound already playing when it started", missed);
      sound_after_stopped = read_log(sound_after).number("now");
    }

    // Two sinks: the recording kept the page drawn after the subscriber left.
    double two_sinks_stopped = 0;
    {
      const auto log = read_log(two_sinks);
      check(log.count() == 0, "a page stays drawn while one of its two sinks remains",
            log.events);
      const auto result = stop(two_sinks, long_take);
      report.metric("twoSinksRecording", result);
      check(result.at("failure").as_string().empty() &&
                result.at("outputFrames").as_double() >= 30 * 20,
            "and its remaining sink kept receiving frames", result);
      two_sinks_stopped = read_log(two_sinks).number("now");
    }

    // Phase C: the last sink left; the page hides once the grace after it ends.
    pump.run(kHidden);
    {
      const auto log = read_log(two_sinks);
      check(states(log, {"hidden", "visible"}), "it hid once the last sink left", log.events);
      check(log.at(0, "at") - two_sinks_stopped >= 29000, "not before that sink's grace ended");
    }
    // The recordings that asked for sound have ended.
    check(states(read_log(sound_before), {"hidden", "visible"}),
          "a page whose sound was never taken hides once its recording ends");
    {
      const auto log = read_log(sound_after);
      check(log.count() == 0, "a page whose sound was taken stays drawn while that sound plays",
            log.events);
      sound_after.evaluate("media.pause()");
    }
    const double sound_after_paused = read_log(sound_after).number("now");
    pump.run(kHidden);
    {
      const auto log = read_log(sound_after);
      check(states(log, {"hidden", "visible"}), "and hides once its sound stops", log.events);
      check(log.at(0, "at") - sound_after_paused >= 29000, "after the grace that follows");
      report.metric("soundTakenStoppedToHiddenMs", log.at(0, "at") - sound_after_stopped);
    }
    browser.close();
    report.json["ok"] = true;
  } catch (const std::exception& error) {
    report.json["error"] = error.what();
  }
  // Recordings and media are evidence only of a failure.
  if (report.json.at("ok") == Json(true)) {
    std::error_code ignored;
    fs::remove_all(pages, ignored);
    for (const auto* name :
         {"hidden-start.webm", "two-sinks.webm", "sound-after.webm", "sound-before.webm"})
      fs::remove(out / name, ignored);
  }
  std::ofstream(out / "results.json") << report.json.dump() << '\n';
  std::cout << report.json.dump() << '\n';
  return report.json.at("ok") == Json(true) ? 0 : 1;
}
