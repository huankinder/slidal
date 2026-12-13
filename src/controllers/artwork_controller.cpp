#include "artwork_controller.h"

#include "cover_projection.h"
#include "core/tidal/routes.h"
#include "core/video/video_engine.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>

#ifdef _WIN32
#include <windows.h>
#elif defined(__linux__)
#include <gio/gio.h>
#endif

namespace slidal
{
namespace
{
using namespace std::chrono_literals;

bool reduced_motion()
{
#ifdef _WIN32
    BOOL enabled = TRUE;
    return SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0) && !enabled;
#elif defined(__linux__)
    auto *source = g_settings_schema_source_get_default();
    auto *schema = source ? g_settings_schema_source_lookup(source, "org.gnome.desktop.interface", TRUE) : nullptr;
    if (!schema)
        return false;
    bool reduced = false;
    if (g_settings_schema_has_key(schema, "enable-animations")) {
        auto *settings = g_settings_new_full(schema, nullptr, nullptr);
        reduced = !g_settings_get_boolean(settings, "enable-animations");
        g_object_unref(settings);
    }
    g_settings_schema_unref(schema);
    return reduced;
#else
    return false;
#endif
}

CoverPixels copy_frame(const video::VideoEngine::Frame &frame)
{
    CoverPixels pixels(frame.width, frame.height);
    auto *dst = pixels.begin();
    for (unsigned y = 0; y < frame.height; ++y)
        std::memcpy(dst + y * frame.width, frame.rgba + y * frame.stride, frame.width * 4);
    return pixels;
}

} // namespace

struct ArtworkController::Renderer : std::enable_shared_from_this<Renderer> {
    struct Request {
        unsigned generation{};
        CoverPixels poster{};
        std::string url;
        int loops{};
        CoverPose target;
        float side{640};
        float perspective{1000};
    };

    explicit Renderer(const slint::ComponentHandle<AppWindow> &window) : weak(window) {}

    template <class Update>
    void update(Update change)
    {
        {
            std::lock_guard lock(mutex);
            change(request);
            dirty = true;
        }
        wake.notify_one();
    }

    void publish(unsigned generation, CoverPixels pixels, bool tilted)
    {
        {
            std::lock_guard lock(mutex);
            if (request.generation != generation)
                return;
            result = std::move(pixels);
            projected = tilted;
            if (pending)
                return;
            pending = true;
        }
        slint::invoke_from_event_loop([self = shared_from_this()] {
            CoverPixels frame;
            bool projected;
            {
                std::lock_guard lock(self->mutex);
                if (!self->pending)
                    return;
                self->pending = false;
                frame = std::move(self->result);
                projected = self->projected;
            }
            if (auto window = self->weak.lock()) {
                auto &view = (*window)->global<ListeningView>();
                view.set_projected(projected);
                view.set_art_frame(frame.width() ? slint::Image(std::move(frame)) : slint::Image{});
            }
        });
    }

    void run(std::stop_token stop)
    {
        using Clock = std::chrono::steady_clock;
        unsigned generation = 0;
        CoverSpring spring;
        std::unique_ptr<video::VideoEngine> movie;
        CoverPixels video_frame{};
        int loops = 0;
        bool attempted = false;
        bool moving = false;
        auto previous = Clock::now();
        auto last_frame = previous;
        while (!stop.stop_requested()) {
            Request desired;
            {
                std::unique_lock lock(mutex);
                if (!movie && !moving)
                    wake.wait(lock, stop, [&] { return dirty; });
                if (stop.stop_requested())
                    break;
                desired = request;
                dirty = false;
            }
            const auto start = Clock::now();
            if (generation != desired.generation) {
                generation = desired.generation;
                movie.reset();
                video_frame = {};
                attempted = false;
                spring = {};
                loops = 0;
            }
            if (!attempted && !desired.url.empty()) {
                attempted = true;
                movie = std::make_unique<video::VideoEngine>();
                if (!movie->load(desired.url, true))
                    movie.reset();
                last_frame = start;
            }

            bool new_frame = false;
            bool reset = false;
            if (movie) {
                using State = video::VideoEngine::State;
                if (movie->failed() || start - last_frame > 10s) {
                    video_frame = {};
                    movie.reset();
                    reset = true;
                } else if (movie->state() == State::stopped) {
                    if (++loops >= desired.loops) {
                        movie.reset();
                    } else {
                        movie->seek_ms(0);
                        movie->play();
                    }
                } else {
                    const auto size = static_cast<unsigned>(std::clamp(desired.side, 256.f, 1280.f));
                    if (auto frame = movie->render_frame(size, size); frame && frame->rgba) {
                        video_frame = copy_frame(*frame);
                        last_frame = start;
                        new_frame = true;
                    }
                }
            }

            const bool was_tilted = !spring.pose.flat();
            const auto seconds = std::chrono::duration<float>(start - previous).count();
            previous = start;
            moving = spring.advance(desired.target, std::clamp(seconds, 0.001f, 0.033f));
            const auto &source = video_frame.width() ? video_frame : desired.poster;
            if (!spring.pose.flat() && source.width() && (moving || new_frame || reset || !was_tilted || !movie)) {
                publish(generation, project_cover(source, spring.pose, desired.side, desired.perspective), true);
            } else if (spring.pose.flat() && (new_frame || was_tilted || reset)) {
                publish(generation, video_frame, false);
            }
            if (moving || movie)
                std::this_thread::sleep_until(start + (moving ? 16ms : 30ms));
        }
    }

    slint::ComponentWeakHandle<AppWindow> weak;
    std::condition_variable_any wake;
    std::mutex mutex;
    Request request;
    CoverPixels result{};
    bool dirty{};
    bool pending{};
    bool projected{};
};

ArtworkController::ArtworkController(tidal::TidalClient &client, CoverLoader &covers,
                                     slint::ComponentHandle<AppWindow> window)
    : client_(client), covers_(covers), window_(std::move(window)),
      renderer_(std::make_shared<Renderer>(window_))
{
    auto &view = window_->global<ListeningView>();
    window_->global<Theme>().set_system_reduced_motion(reduced_motion());
    view.on_request_artwork([this](int album, bool animated, int loops) { select(album, animated, loops); });
    view.on_artwork_pointer([this](float x, float y, float side, float tilt, float distance, float shine) {
        renderer_->update([&](auto &state) {
            state.target = CoverPose::target(x, y, tilt, shine);
            state.side = side;
            state.perspective = distance;
        });
    });
}

ArtworkController::~ArtworkController() = default;

void ArtworkController::select(int album, bool animate, int loops)
{
    album_ = album;
    animate_ = animate;
    auto &view = window_->global<ListeningView>();
    view.set_poster({});
    view.set_art_frame({});
    view.set_projected(false);
    if (album && !worker_.joinable()) {
        worker_ = std::jthread([renderer = renderer_](std::stop_token stop) {
#ifdef _WIN32
            const auto com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
#endif
            renderer->run(stop);
#ifdef _WIN32
            if (SUCCEEDED(com))
                CoUninitialize();
#endif
        });
    }
    const auto still = album ? window_->global<Player>().get_cover().to_rgba8() : std::nullopt;
    renderer_->update([&](auto &state) {
        ++state.generation;
        state.url.clear();
        state.poster = still.value_or(CoverPixels{});
        state.target = {};
        state.loops = std::clamp(loops, 1, 100);
        renderer_->pending = false;
        renderer_->result = {};
    });
    if (album <= 0)
        return;
    if (cached_id_ == album) {
        show(cached_);
        return;
    }
    client_.get_json<tidal::AlbumArtwork>(
        tidal::routes::album(std::to_string(album)), {{"include", "coverArt"}}, tidal::parse_album_artwork,
        [this, album](tidal::AlbumArtwork artwork) {
            if (album != album_)
                return;
            cached_id_ = album;
            cached_ = std::move(artwork);
            show(cached_);
        },
        [](const tidal::Error &) {});
}

void ArtworkController::show(const tidal::AlbumArtwork &artwork)
{
    covers_.when_ready(artwork.poster, [this, album = album_](slint::Image poster) {
        if (album != album_)
            return;
        window_->global<ListeningView>().set_poster(poster);
        if (const auto pixels = poster.to_rgba8())
            renderer_->update([&](auto &state) { state.poster = *pixels; });
    });
    if (animate_ && !artwork.animation.empty())
        renderer_->update([&](auto &state) { state.url = artwork.animation; });
}

} // namespace slidal
