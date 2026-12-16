module;
#include <rstd/macro.hpp>
#include <rstd/test/gtest.hpp>

module vecgltf.tests:controls;
import vecgltf;
import vecgltf.render;
import vecgltf.presentation;
import vecgltf.viewer.camera;
import vecgltf.viewer.panel;
import vecgltf.viewer.model;
import vui.render;
import vectext;
import rstd.test;
import :output;
using namespace rstd::prelude;
using namespace rstd::literals;
namespace gltf = vecgltf;
namespace vecgltf_test::controls
{
void wait_for_reload(vui::UiSession& session) {
    auto start = rstd::time::Instant::now();
    while (! session.delivery_pending()) {
        rstd_assert(start.elapsed().as_millis().to_primitive() < 5000);
        rstd::thread::sleep(rstd::time::Duration::from_millis(u64(1)));
    }
}

TEST(Viewer, ReloadDelivery) {
    vui::UiSession session(vui::MutationReporting::All, { usize(1), usize(1) });
    auto&          document = session.document();
    document.mount(document.create<vui::Stack>({}).unwrap()).unwrap();
    auto advance = [&] {
        session.advance({}, { 1, {} }, { { 60, 60 }, 1, 1 }).unwrap();
    };
    advance();
    viewer::Reload unused(session);
    unused.close();
    rstd_assert(unused.request("data/triangle.glb"_str).is_err());
    rstd::sync::Mutex<unsigned> wakes { 0 };
    rstd::sync::Condvar         changed;
    const auto                  owner = rstd::thread::current_id();
    auto                        waker = vui::FrameWaker::make([&] {
        if (rstd::thread::current_id() == owner) return vui::FrameWakeResult::Queued;
        auto count = wakes.lock().unwrap();
        if (++*count == 1) return vui::FrameWakeResult::Failed;
        changed.notify_one();
        return vui::FrameWakeResult::Queued;
    });
    session.set_frame_waker(Some(rstd::move(waker))).unwrap();
    viewer::Reload reload(session);
    reload.request("data/missing.gltf"_str).unwrap();
    {
        auto count  = wakes.lock().unwrap();
        auto result = changed.wait_timeout_while(
            count, rstd::time::Duration::from_secs(u64(5)), [](unsigned n) {
                return n < 2;
            });
        rstd_assert(! result.timed_out() && *count == 2);
    }
    session.set_frame_waker(None()).unwrap();
    rstd_assert(session.delivery_pending() && ! reload.ready());
    reload.request("data/triangle.glb"_str).unwrap();
    wait_for_reload(session);
    advance();
    rstd_assert(reload.take().unwrap().is_ok());
    reload.request("data/triangle.glb"_str).unwrap();
    wait_for_reload(session);
    advance();
    rstd_assert(reload.ready());
    reload.request("data/missing.gltf"_str).unwrap();
    rstd_assert(! reload.ready());
    wait_for_reload(session);
    advance();
    rstd_assert(reload.take().unwrap().is_err());

    auto busy = session
                    .receiver<int>([](int) {
                    })
                    .unwrap();
    busy.sender().try_send(1).unwrap();
    for (unsigned i = 0; i < 20; ++i) reload.request("data/missing.gltf"_str).unwrap();
    reload.request("data/triangle.gltf"_str).unwrap();
    advance();
    wait_for_reload(session);
    advance();
    auto accepted = reload.take().unwrap().unwrap();
    rstd_assert(accepted.asset->source.as_str() == "data/triangle.gltf"_str);
    reload.request("data/triangle.glb"_str).unwrap();
    wait_for_reload(session);
    reload.close();
    rstd_assert(! session.delivery_pending() && ! reload.ready());
    rstd_assert(reload.request("data/triangle.glb"_str).is_err());
    session.close().unwrap();
}

TEST(Viewer, Controls) {
    auto                asset = gltf::LoadAsset("data/triangle.gltf"_str).unwrap();
    gltf::SceneInstance instance(asset.clone());
    vui::UiSession      session;
    auto&               ui    = session.document();
    auto                fonts = Box<vectext::SystemTextService>::make();
    ui.set_text_service(Box<vui::TextService>::from_raw(
                            rstd::move(fonts).into_raw().template cast<vui::TextService>()))
        .unwrap();
    auto style = vui::NodeStyleBuilder{}.width(960).height(720).build();
    auto     root       = ui.create<vui::Stack>(style).unwrap();
    auto     viewport   = ui.append<vui::SceneViewport>(root, style).unwrap();
    unsigned viewport_events {}, root_keys {};
    bool     take_capture {};
    session.input()
        .on(viewport,
            vui::EventType::PointerDown,
            [&](auto&, const auto&) {
                ++viewport_events;
            })
        .unwrap();
    session.input()
        .on(root, vui::EventType::PointerMove,
            [&](auto& context, const auto& event) {
                if (take_capture && event.input.device == 27) {
                    take_capture = false;
                    context.capture_pointer().unwrap();
                }
            }, vui::RoutePhase::Capture)
        .unwrap();
    session.input()
        .on(
            root,
            vui::EventType::KeyDown,
            [&](auto&, const auto&) {
                ++root_keys;
            },
            vui::RoutePhase::Bubble)
        .unwrap();
    viewer::Panel panel(session, root);
    panel.update(instance, gltf::invalid_index, true, {}, ""_str);
    ui.mount(root).unwrap();
    rstd::uint64_t time {};
    double         height { 720 };
    auto           advance = [&](vui::InputEvent event) {
        session
            .advance(slice<vui::InputEvent>::from_raw_parts(&event, usize(1)),
                     { ++time, {} },
                     { { 960, height }, 1, 1 })
            .unwrap();
    };
    session.advance({}, { ++time, {} }, { { 960, 720 }, 1, 1 }).unwrap();
    auto click = [&](double x, double y) {
        vui::InputEvent event;
        event.type     = vui::EventType::PointerDown;
        event.button   = vui::PointerButton::Primary;
        event.position = { x, y };
        advance(event);
        event.type = vui::EventType::PointerUp;
        advance(event);
    };
    auto command = [&](viewer::Action action) {
        auto commands = panel.take_commands();
        rstd_assert(commands.len() == usize(1) && gltf::at(commands, 0).action == action);
        return gltf::at(commands, 0).value;
    };
    auto drag_timeline = [&](double y, viewer::Action action) {
        vui::InputEvent event;
        event.device = 27;
        event.type = vui::EventType::PointerDown;
        event.button = vui::PointerButton::Primary;
        event.position = { 70, y };
        advance(event);
        rstd_assert(gltf::absolute(command(action) - 0.25f) < 0.001f);
        event.button = vui::PointerButton::Secondary;
        advance(event);
        event.type = vui::EventType::PointerUp;
        advance(event);
        rstd_assert(panel.take_commands().is_empty());
        event.type = vui::EventType::PointerDown;
        event.button = vui::PointerButton::Primary;
        event.device = 28;
        advance(event);
        rstd_assert(panel.take_commands().is_empty());
        event.type = vui::EventType::PointerMove;
        event.position = { 200, y };
        advance(event);
        rstd_assert(panel.take_commands().is_empty());
        event.type = vui::EventType::PointerUp;
        advance(event);
        rstd_assert(panel.take_commands().is_empty());
        event.device = 27;
        event.type = vui::EventType::PointerMove;
        event.position = { 178, y };
        advance(event);
        rstd_assert(gltf::absolute(command(action) - 0.75f) < 0.001f);
        event.type = vui::EventType::PointerCancel;
        advance(event);
        rstd_assert(panel.take_commands().is_empty());
        event.type = vui::EventType::PointerDown;
        event.position = { 124, y };
        advance(event);
        rstd_assert(gltf::absolute(command(action) - 0.5f) < 0.001f);
        take_capture = true;
        event.type = vui::EventType::PointerMove;
        event.position = { 178, y };
        advance(event);
        rstd_assert(gltf::absolute(command(action) - 0.75f) < 0.001f);
        rstd_assert(session.input().captured(0, 27) == Some(root));
        event.type = vui::EventType::PointerUp;
        advance(event);
        event.type = vui::EventType::PointerDown;
        event.position = { 124, y };
        advance(event);
        rstd_assert(gltf::absolute(command(action) - 0.5f) < 0.001f);
        event.type = vui::EventType::PointerUp;
        advance(event);
        event.type = vui::EventType::PointerMove;
        event.position = { 200, y };
        advance(event);
        rstd_assert(panel.take_commands().is_empty());
    };
    auto scroll = [&](double pixels) {
        vui::InputEvent event;
        event.type         = vui::EventType::Wheel;
        event.position     = { 120, 300 };
        event.scroll_delta = { 0, pixels };
        event.scroll_unit  = vui::ScrollUnit::Pixels;
        advance(event);
    };
    click(40, 180);
    command(viewer::Action::Scene);
    rstd_assert(viewport_events == 0);
    click(40, 344);
    command(viewer::Action::CameraRecord);
    viewer::CameraTrackStatus camera_track;
    camera_track.keyframes = usize(2);
    camera_track.time      = 1;
    camera_track.duration  = 2;
    camera_track.active    = true;
    camera_track.dirty     = true;
    panel.update(instance, gltf::invalid_index, true, {}, ""_str, camera_track);
    click(40, 434);
    command(viewer::Action::CameraPlay);
    click(140, 434);
    command(viewer::Action::CameraLoop);
    click(124, 476);
    rstd_assert(gltf::absolute(command(viewer::Action::CameraSeek) - 0.5f) < 0.001f);
    drag_timeline(476, viewer::Action::CameraSeek);
    vui::InputEvent key;
    key.type = vui::EventType::KeyDown;
    key.key  = vui::Key::End;
    advance(key);
    rstd_assert(command(viewer::Action::CameraSeek) == 1);
    key.key = vui::Key::Home;
    advance(key);
    rstd_assert(command(viewer::Action::CameraSeek) == 0);
    key.key = vui::Key::Right;
    advance(key);
    rstd_assert(gltf::absolute(command(viewer::Action::CameraSeek) - 0.01f) < 0.001f);
    key.key = vui::Key::Left;
    advance(key);
    rstd_assert(command(viewer::Action::CameraSeek) == 0);
    rstd_assert(root_keys == 0 && viewport_events == 0);
    click(40, 672);
    command(viewer::Action::Play);
    scroll(100);
    click(124, 644);
    rstd_assert(gltf::absolute(command(viewer::Action::Seek) - 0.5f) < 0.001f);
    drag_timeline(644, viewer::Action::Seek);
    key.key = vui::Key::End;
    advance(key);
    rstd_assert(command(viewer::Action::Seek) == 1);
    key.key = vui::Key::Home;
    advance(key);
    rstd_assert(command(viewer::Action::Seek) == 0);
    rstd_assert(root_keys == 0 && viewport_events == 0);
    click(600, 200);
    rstd_assert(viewport_events == 1);
    height = 400;
    panel.resize(height);
    session.advance({}, { ++time, {} }, { { 960, height }, 1, 1 }).unwrap();
    scroll(1000);
    click(40, 248);
    command(viewer::Action::Reload);
    scroll(-1000);
    scroll(300);
    click(40, 44);
    command(viewer::Action::CameraRecord);
    click(140, 44);
    command(viewer::Action::CameraRemove);
    click(40, 134);
    command(viewer::Action::CameraPlay);
    click(140, 134);
    command(viewer::Action::CameraLoop);
    click(124, 176);
    rstd_assert(gltf::absolute(command(viewer::Action::CameraSeek) - 0.5f) < 0.001f);
    click(40, 220);
    command(viewer::Action::CameraIntervalDown);
    click(208, 220);
    command(viewer::Action::CameraIntervalUp);
    click(40, 260);
    command(viewer::Action::CameraClear);
    click(140, 260);
    command(viewer::Action::CameraSave);
    rstd_assert(viewport_events == 1);
    vui::gpu::Renderer gpu;
    gpu.initialize(true).unwrap();
    auto                 device   = gpu.device_session().unwrap();
    auto                 renderer = gltf::Renderer::create(device, { 64, 64 }).unwrap();
    vecgltf_test::Output output(device);
    output.resize({ 64, 64 });
    rstd::uint64_t output_version {};
    auto           prepared   = renderer.prepare(asset.clone()).unwrap();
    auto           generation = asset->generation;
    viewer::Reload                  reload(session);
    Option<gltf::BoundPresentation> settings;
    gltf::PrepareOptions            prepare;
    auto                            replace = [&](ref<str> path, ref<str> profile = {}) {
        reload.request(path, profile).unwrap();
        wait_for_reload(session);
        session.advance({}, { ++time, {} }, { { 960, height }, 1, 1 }).unwrap();
        return viewer::apply_reload(
            renderer, reload.take().unwrap(), asset, prepared, instance, settings, prepare);
    };
    rstd_assert(replace("data/missing.gltf"_str).is_err());
    rstd_assert(asset->generation == generation && prepared.generation() == generation &&
                instance.asset().generation == generation);
    replace("data/triangle.glb"_str).unwrap();
    rstd_assert(asset->generation != generation && prepared.generation() == asset->generation);
    replace("samples/AnimatedMorphCube.glb"_str, "samples/presentation.json"_str).unwrap();
    generation = asset->generation;
    rstd_assert(settings && settings->generation() == generation);
    rstd_assert(gltf::ResolvePresentation(*settings, instance).is_ok());
    // This presentation expects a single scene root. The triangle has two.
    rstd_assert(replace("data/triangle.glb"_str, "samples/presentation.json"_str).is_err());
    rstd_assert(asset->generation == generation && prepared.generation() == generation &&
                settings->generation() == generation);
    rstd_assert(gltf::ResolvePresentation(*settings, instance).is_ok());
    reload.close();
    gltf::OrbitCamera camera;
    camera.fit(instance.bounds());
    auto frame = output.render(renderer, prepared, instance, camera.view(1)).unwrap();
    output.drain();
    renderer.close();
    session.close().unwrap();
    gpu.shutdown().unwrap();
    rstd_assert(device.validation_errors() == 0);
    rstd::io::println("controls: routing, scrolling, seeking and transactional reload passed");
}
} // namespace vecgltf_test::controls
