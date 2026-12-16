export module vecgltf.viewer.model;
import rstd;
import vui;
import vecgltf;
import vecgltf.render;
import vecgltf.presentation;
export namespace viewer
{
using namespace rstd::prelude;
struct Model {
    rstd::sync::Arc<vecgltf::Asset>    asset;
    Option<vecgltf::BoundPresentation> settings;
};
using LoadedModel = Result<Model, vecgltf::Error>;

class Reload {
    struct Request {
        String                     path, settings_file;
        vui::UiSender<LoadedModel> sender;

        auto load() const -> LoadedModel {
            auto asset = vecgltf::LoadAsset(path.as_str());
            if (asset.is_err()) return Err(asset.unwrap_err());
            Model next { asset.unwrap(), {} };
            if (! settings_file.is_empty() && sender.current()) {
                auto spec = vecgltf::LoadPresentation(settings_file.as_str());
                if (spec.is_err()) return Err(spec.unwrap_err());
                // Model reload keeps the environment textures already owned by the renderer.
                spec->environment = None();
                auto bound        = vecgltf::BindPresentation(spec.unwrap(), next.asset.clone());
                if (bound.is_err()) return Err(bound.unwrap_err());
                next.settings = Some(bound.unwrap());
            }
            return Ok(rstd::move(next));
        }
    };
    struct Pending {
        Option<Request> next;
        bool            closed {};
    };
    struct Worker {
        rstd::sync::Mutex<Pending> pending;
        rstd::sync::Condvar        changed;

        auto take() -> Option<Request> {
            auto guard = pending.lock().unwrap();
            while (! guard->closed && ! guard->next) changed.wait(guard);
            return guard->next.take();
        }
        void run() {
            while (auto request = take()) {
                if (! request->sender.current()) continue;
                auto loaded = request->load();
                for (;;) {
                    auto sent = request->sender.try_send(rstd::move(loaded));
                    if (sent.is_ok()) {
                        if (sent->wake == Some(vui::FrameWakeResult::Failed))
                            request->sender.request_wake();
                        break;
                    }
                    auto failure = sent.unwrap_err();
                    if (failure.error != vui::UiSendError::Full) break;
                    loaded     = rstd::move(failure.message);
                    auto guard = pending.lock().unwrap();
                    if (guard->closed || guard->next) break;
                    changed.wait_timeout(guard, rstd::time::Duration::from_millis(u64(5)));
                }
            }
        }
    };
    vui::UiSession*                        session_;
    Worker                                 worker_;
    Option<rstd::thread::JoinHandle<void>> thread_;
    Option<vui::UiReceiver<LoadedModel>>   receiver_;
    Option<LoadedModel>                    ready_;

public:
    explicit Reload(vui::UiSession& session): session_(&session) {}
    Reload(const Reload&) = delete;
    ~Reload() { close(); }

    auto request(ref<str> path, ref<str> settings_file = {}) -> Result<empty, vui::UiError> {
        if (! session_) return Err(vui::UiError::Cancelled);
        ready_ = None();
        if (! receiver_) {
            auto opened = session_->receiver<LoadedModel>(
                [this](LoadedModel loaded) {
                    ready_ = Some(rstd::move(loaded));
                },
                vui::UiDelivery::Latest);
            if (opened.is_err()) return Err(opened.unwrap_err());
            receiver_ = Some(opened.unwrap());
        } else {
            auto renewed = receiver_->renew();
            if (renewed.is_err()) return Err(renewed.unwrap_err());
        }
        if (! thread_) {
            auto started = rstd::thread::spawn([&worker = worker_] {
                worker.run();
            });
            if (started.is_err()) return Err(vui::UiError::Limit);
            thread_ = Some(started.unwrap());
        }
        Request request { String::make(path), String::make(settings_file), receiver_->sender() };
        auto    guard = worker_.pending.lock().unwrap();
        guard->next   = Some(rstd::move(request));
        worker_.changed.notify_one();
        return Ok(empty {});
    }
    auto ready() const -> bool { return ready_.is_some(); }
    auto take() -> Option<LoadedModel> { return ready_.take(); }
    void close() {
        if (! session_) return;
        session_ = nullptr;
        if (receiver_) receiver_->disconnect();
        ready_ = None();
        if (! thread_) return;
        {
            auto guard    = worker_.pending.lock().unwrap();
            guard->closed = true;
            guard->next   = None();
            worker_.changed.notify_one();
        }
        thread_.take().unwrap().join().unwrap();
    }
};

auto apply_reload(vecgltf::Renderer&                  renderer,
                  LoadedModel                         loaded,
                  rstd::sync::Arc<vecgltf::Asset>&    asset,
                  vecgltf::PreparedAsset&             prepared,
                  vecgltf::SceneInstance&             instance,
                  Option<vecgltf::BoundPresentation>& settings,
                  vecgltf::PrepareOptions&            options) -> Result<empty, vecgltf::Error> {
    if (loaded.is_err()) return Err(loaded.unwrap_err());
    auto next = loaded.unwrap();
    auto prepare = next.settings ? next.settings->prepare_options() : vecgltf::PrepareOptions {};
    prepare.max_anisotropy = options.max_anisotropy;
    auto gpu               = renderer.prepare(next.asset.clone(), prepare);
    if (gpu.is_err()) return Err(gpu.unwrap_err());
    auto scene = vecgltf::SceneInstance(next.asset.clone(), vecgltf::SceneBoundsMode::Conservative);
    prepared   = gpu.unwrap();
    asset      = rstd::move(next.asset);
    settings   = rstd::move(next.settings);
    options    = rstd::move(prepare);
    instance   = rstd::move(scene);
    return Ok(empty {});
}
} // namespace viewer
