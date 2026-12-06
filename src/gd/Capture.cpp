// Offline video render. The engine drives game time (fixed ticks per output frame), this file only
// reads pixels right after each frame is drawn and hands them to the ffmpeg pipe.
#include <Geode/Geode.hpp>
#include <Geode/cocos/platform/CCGL.h>
#include <cstdlib>
#include <ctime>
#include "Runtime.hpp"

using namespace geode::prelude;

namespace mbgd {
namespace {

void notify(const std::string& s) { Notification::create(s, NotificationIcon::None, 1.5f)->show(); }

std::string songPathFor(PlayLayer* pl) {
    auto* lvl = pl->m_level;
    if (!lvl) return {};
    // VERIFY: custom songs via MusicDownloadManager, official songs via LevelTools + file utils.
    if (lvl->m_songID > 0) return std::string(MusicDownloadManager::sharedState()->pathForSong(lvl->m_songID));
    std::string name = LevelTools::getAudioFileName(lvl->m_audioTrack);
    return CCFileUtils::sharedFileUtils()->fullPathForFilename(name.c_str(), false);
}

} // namespace

void startRender() {
    auto& rt = Runtime::get(); auto* pl = PlayLayer::get();
    if (!pl) return;
    if (!mb::VideoPipe::supported()) return notify("Video render is not supported on this platform");
    if (rt.engine.macro().inputs.empty()) return notify("Record or load a macro first");

    auto* m = Mod::get();
    const auto fs = CCEGLView::get()->getFrameSize();                          // VERIFY: framebuffer size on HiDPI
    mb::VideoOptions o;
    o.width = static_cast<int>(fs.width) & ~1;                                 // even sizes for yuv420p
    o.height = static_cast<int>(fs.height) & ~1;
    o.fps = static_cast<int>(m->getSettingValue<int64_t>("video-fps"));
    o.crf = static_cast<int>(m->getSettingValue<int64_t>("video-crf"));
    o.codec = m->getSettingValue<std::string>("video-codec");
    const std::string ff = m->getSettingValue<std::string>("ffmpeg-path");
    o.ffmpegPath = ff.empty() ? "ffmpeg" : ff;
    std::string dir = m->getSettingValue<std::string>("video-out-dir");
    if (dir.empty()) dir = std::string(m->getSaveDir().string());     // Geode 6: asp::fs::Path
    const auto stamp = std::to_string(static_cast<long long>(std::time(nullptr)));
    rt.renderFinalPath = dir + "/macro_" + stamp + ".mp4";
    rt.renderRawPath = dir + "/macro_" + stamp + "_video.mp4";
    o.outPath = rt.renderRawPath;
    rt.videoOpts = o;
    rt.songPath = songPathFor(pl);

    if (!rt.video.open(o)) return notify("Could not start ffmpeg (check the path in settings)");
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    rt.renderFrames = 0; rt.renderActive = true;

    if (rt.engine.mode() != mb::Mode::Idle) rt.engine.stop();
    rt.engine.startReplay(rt.engine.macro());
    rt.engine.setRenderFps(o.fps);
    pl->resetLevel();
    notify("Rendering offline...");
}

void captureFrame() {
    auto& rt = Runtime::get();
    if (!rt.video.isOpen()) { rt.renderActive = false; return; }
    auto buf = rt.video.acquire();
    glReadPixels(0, 0, rt.videoOpts.width, rt.videoOpts.height, GL_RGBA, GL_UNSIGNED_BYTE, buf.data());
    if (!rt.video.push(std::move(buf))) { stopRender(); return; }
    ++rt.renderFrames;
}

void stopRender() {
    auto& rt = Runtime::get();
    if (!rt.renderActive && !rt.video.isOpen()) return;
    rt.renderActive = false;
    rt.engine.setRenderFps(0);
    const int rc = rt.video.close();
    if (rc != 0 || rt.video.failed()) { notify("Render failed (ffmpeg error)"); return; }
    // Mux the level music under the video. Music only for now: sound effects are not rendered offline yet.
    bool muxed = false;
    if (!rt.songPath.empty() && rt.renderFrames > 0) {
        const double secs = static_cast<double>(rt.renderFrames) / rt.videoOpts.fps;
        // VERIFY: assumes the song starts at offset 0 (add the level's song offset here if needed).
        auto cmd = mb::buildMuxCommand(rt.videoOpts.ffmpegPath, rt.renderRawPath, rt.songPath, 0.0, secs, rt.renderFinalPath);
#ifdef _WIN32
        cmd = "\"" + cmd + "\"";
#endif
        muxed = std::system(cmd.c_str()) == 0;
        if (muxed) { std::error_code ec; std::filesystem::remove(rt.renderRawPath, ec); }
    }
    notify(muxed ? "Render done (with music)" : "Render done (video only)");
}

} // namespace mbgd
