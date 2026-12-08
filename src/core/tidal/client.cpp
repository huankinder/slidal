#include "client.h"

#include "config.h"
#include "json.h"
#include "retry_after.h"

#include <cpr/cpr.h>

#include <algorithm>
#include <chrono>
#include <thread>

namespace slidal::tidal
{

namespace
{

constexpr unsigned k_client_workers = 4;

} // namespace

TidalClient::TidalClient(TokenStore &tokens, Dispatcher dispatch, std::string_view locale)
    : tokens_(tokens), dispatch_(std::move(dispatch)), locale_(locale)
{
    workers_.reserve(k_client_workers);
    for (unsigned index = 0; index < k_client_workers; ++index)
        workers_.emplace_back([this] { run(); });
}

TidalClient::~TidalClient()
{
    {
        std::lock_guard lock(mutex_);
        stopped_ = true;
    }
    cv_.notify_all();
    for (auto &worker : workers_)
        if (worker.joinable())
            worker.join();
}

void TidalClient::set_locale(std::string_view locale)
{
    locale_ = locale;
}

Params TidalClient::desktop_params() const
{
    return {
        {"deviceType", "DESKTOP"},
        {"systemType", "DESKTOP"},
        {"clientVersion", std::string{config::client_version}},
        {"locale", locale_},
    };
}

void TidalClient::submit(std::function<void(cpr::Session &)> task)
{
    {
        std::lock_guard lock(mutex_);
        if (stopped_)
            return;
        tasks_.push_back(std::move(task));
    }
    cv_.notify_one();
}

void TidalClient::run()
{
    cpr::Session session;
    session.SetAcceptEncoding(cpr::AcceptEncoding{{cpr::AcceptEncodingMethods::gzip}});

    for (;;) {
        std::function<void(cpr::Session &)> task;
        {
            std::unique_lock lock(mutex_);
            cv_.wait(lock, [this] { return stopped_ || !tasks_.empty(); });
            if (stopped_ || tasks_.empty())
                return;
            task = std::move(tasks_.front());
            tasks_.pop_front();
        }
        task(session);
    }
}

void TidalClient::post(std::function<void()> fn)
{
    dispatch_(std::move(fn));
}

void TidalClient::authenticate(std::function<void(SessionRestore)> on_done)
{
    submit(
        [this, on_done = std::move(on_done)](cpr::Session &) {
            auto result = SessionRestore::missing;
            const KeychainResult loaded = tokens_.load();
            if (loaded == KeychainResult::error) {
                result = SessionRestore::keychain_failed;
            } else if (loaded == KeychainResult::loaded) {
                switch (tokens_.refresh(tokens_.session())) {
                case RefreshResult::ok:
                    result = SessionRestore::restored;
                    break;
                case RefreshResult::revoked:
                    result = SessionRestore::expired;
                    break;
                case RefreshResult::failed:
                    result = SessionRestore::unreachable;
                    break;
                }
            }
            post([on_done, result] { on_done(result); });
        });
}

TidalClient::Fetched TidalClient::fetch(cpr::Session &session, const Route &route,
                                        const Params &params, std::uint64_t auth_session,
                                        const http_method method, const std::string &body,
                                        const std::string &idempotency_key)
{
    const std::string url = std::string{route.base} + std::string{route.path};

    const auto make_headers = [&](const std::string &token) {
        cpr::Header headers;
        headers["Accept"] = std::string{route.accept};
        headers["User-Agent"] = std::string{config::user_agent};
        if (route.authenticated)
            headers["Authorization"] = "Bearer " + token;
        for (const auto &[key, value] : route.extra_headers)
            headers[key] = value;
        if (!body.empty()) {
            headers["Content-Type"] = std::string{routes::jsonapi_accept};
            headers["Idempotency-Key"] = idempotency_key;
        }
        return headers;
    };

    cpr::Parameters cpr_params;
    for (const auto &[key, value] : params)
        cpr_params.Add(cpr::Parameter{key, value});

    const auto send = [&] {
        const std::string token = route.authenticated ? tokens_.access_token(auth_session)
                                                      : std::string{};
        if (route.authenticated && token.empty()) {
            cpr::Response unauthorized;
            unauthorized.status_code = 401;
            return unauthorized;
        }
        session.RemoveContent();
        session.SetUrl(cpr::Url{url});
        session.SetHeader(make_headers(token));
        session.SetParameters(cpr_params);
        session.SetTimeout(cpr::Timeout{30000});
        if (!body.empty())
            session.SetBody(cpr::Body{body});
        else if (method != http_method::get)
            session.SetBody(cpr::Body{""});
        switch (method) {
        case http_method::get:
            return session.Get();
        case http_method::post:
            return session.Post();
        case http_method::patch:
            return session.Patch();
        case http_method::del:
            return session.Delete();
        }
        return session.Get();
    };

    using namespace std::chrono;
    const auto remaining = [&] {
        std::lock_guard lock(mutex_);
        const auto limit = rate_limits_.find(route.base);
        return limit == rate_limits_.end() ? seconds::zero()
            : std::max(seconds::zero(), ceil<seconds>(limit->second - steady_clock::now()));
    };
    const auto request = [&] {
        if (remaining() > seconds::zero()) {
            cpr::Response limited;
            limited.status_code = 429;
            return limited;
        }
        auto response = send();
        if (response.status_code == 429) {
            const auto header = response.header.find("Retry-After");
            auto delay = retry_after(header == response.header.end() ? std::string_view{} : std::string_view{header->second},
                                     system_clock::now());
            const auto now = steady_clock::now();
            delay = std::min(delay, duration_cast<seconds>(steady_clock::time_point::max() - now));
            std::lock_guard lock(mutex_);
            auto &limit = rate_limits_[std::string{route.base}];
            limit = std::max(limit, now + delay);
        }
        return response;
    };
    if (auto delay = remaining(); delay > seconds::zero())
        return {429, {}, {}, delay};
    if (route.authenticated && tokens_.refresh(auth_session) != RefreshResult::ok)
        return {401, {}, "Not authenticated"};

    cpr::Response response = request();
    if (response.status_code == 401 && route.authenticated && tokens_.refresh(auth_session) == RefreshResult::ok)
        response = request();
    if (response.status_code == 429) {
        const auto delay = remaining();
        if (delay <= seconds{5}) {
            std::this_thread::sleep_for(delay);
            response = request();
        }
    }

    Fetched fetched;
    fetched.status = response.status_code;
    if (fetched.status == 429)
        fetched.retry_in = remaining();
    fetched.body = std::move(response.text);
    if (response.error.code != cpr::ErrorCode::OK)
        fetched.transport_error = response.error.message;
    return fetched;
}

void TidalClient::get_playback_info(int track_id, StreamingQuality quality, std::function<void(std::string)> on_ok,
                                    std::function<void(Error)> on_error)
{
    const std::string name{quality_name(quality)};
    get_raw(routes::playback_info(std::to_string(track_id), name),
            {{"audioquality", name}, {"playbackmode", "STREAM"}, {"assetpresentation", "FULL"}},
            std::move(on_ok), std::move(on_error));
}

void TidalClient::get_raw(Route route, Params params, std::function<void(std::string)> on_ok,
                          std::function<void(Error)> on_err)
{
    submit(
        [this, route, params = std::move(params), auth_session = tokens_.session(),
         on_ok = std::move(on_ok),
         on_err = std::move(on_err)](cpr::Session &session) mutable {
            Fetched fetched = fetch(session, route, params, auth_session);
            if (fetched.status != 200) {
                Error error = make_error(fetched);
                post_response(route, auth_session, [on_err, error] { on_err(error); });
                return;
            }

            post_response(route, auth_session,
                          [on_ok, body = std::move(fetched.body)]() mutable { on_ok(std::move(body)); });
        });
}

void TidalClient::upload_raw(std::string url, std::string method, std::string content_type,
                             std::vector<std::pair<std::string, std::string>> headers,
                             std::shared_ptr<const std::string> body, std::function<void()> on_ok,
                             std::function<void(Error)> on_err)
{
    submit([this, url = std::move(url), method = std::move(method),
            content_type = std::move(content_type), headers = std::move(headers),
            body = std::move(body), on_ok = std::move(on_ok),
            on_err = std::move(on_err)](cpr::Session &session) mutable {
        const auto fail = [this, on_err](Error error) {
            post([on_err, error = std::move(error)] { on_err(error); });
        };

        if (url.rfind("https://", 0) != 0) {
            fail({0, "upload", "Upload link is not HTTPS"});
            return;
        }
        if (method != "PUT" && method != "POST") {
            fail({0, "upload", "Unsupported upload method"});
            return;
        }

        cpr::Header request_headers;
        for (const auto &[key, value] : headers)
            request_headers[key] = value;
        if (!content_type.empty())
            request_headers["Content-Type"] = content_type;

        session.RemoveContent();
        session.SetUrl(cpr::Url{url});
        session.SetHeader(request_headers);
        session.SetParameters(cpr::Parameters{});
        session.SetTimeout(cpr::Timeout{120000});
        session.SetBody(cpr::Body{*body});

        const cpr::Response response = method == "POST" ? session.Post() : session.Put();
        if (response.status_code / 100 != 2) {
            Fetched fetched;
            fetched.status = response.status_code;
            fetched.body = response.text;
            if (response.error.code != cpr::ErrorCode::OK)
                fetched.transport_error = response.error.message;
            fail(make_error(fetched));
            return;
        }

        post([on_ok] { on_ok(); });
    });
}

Error TidalClient::make_error(const Fetched &fetched)
{
    Error error;
    error.status = fetched.status;
    error.retry_in = fetched.retry_in;

    if (!fetched.transport_error.empty()) {
        error.message = fetched.transport_error;
        return error;
    }

    error.message = "Request failed (HTTP " + std::to_string(fetched.status) + ")";

    simdjson::dom::parser parser;
    simdjson::dom::element root;
    if (parser.parse(fetched.body).get(root) != simdjson::SUCCESS)
        return error;

    if (const auto errors = json::array(root, "errors")) {
        if (const auto first = json::first(*errors)) {
            error.code = json::str(*first, "code");
            if (const std::string detail = json::str(*first, "detail"); !detail.empty())
                error.message = detail;
            return error;
        }
    }

    for (const std::string_view key : {"code", "detail", "message", "error"}) {
        const std::string value = json::str(root, key);
        if (value.empty())
            continue;
        if (key == "code") {
            if (error.code.empty())
                error.code = value;
            continue;
        }
        error.message = value;
        break;
    }

    return error;
}

} // namespace slidal::tidal
