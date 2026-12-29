/*
 * Iroise: the Sailfish OS front end for the Ladybird engine.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Base64.h>
#include <AK/Format.h>
#include <AK/HashMap.h>
#include <AK/HashTable.h>
#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/JsonValue.h>
#include <AK/LexicalPath.h>
#include <AK/QuickSort.h>
#include <AK/StringBuilder.h>
#include <AK/Time.h>
#include <LibCore/ElapsedTimer.h>
#include <LibCore/File.h>
#include <LibCore/Environment.h>
#include <LibCore/GeolocationProvider.h>
#include <LibCore/EventLoop.h>
#include <LibCore/Timer.h>
#include <LibGfx/Bitmap.h>
#include <LibGfx/ImageFormats/PNGWriter.h>
#include <LibGfx/SystemTheme.h>
#include <LibMain/Main.h>
#include <LibUnicode/Locale.h>
#include <LibWebCommon/CSS/PreferredColorScheme.h>
#include <LibWebCommon/HTML/ColorPickerUpdateState.h>
#include <LibWebCommon/HTML/FileFilter.h>
#include <LibWebCommon/HTML/SelectItem.h>
#include <LibWebCommon/HTML/SelectedFile.h>
#include <LibWebCommon/Page/EventResult.h>
#include <LibWebCommon/Page/InputEvent.h>
#include <LibWebCommon/Page/ScreenWakeLockState.h>
#include <LibWebCommon/Permissions/Permissions.h>
#include <LibWebCommon/WebView/ConsoleOutput.h>
#include <LibWebCommon/WebView/Debugger.h>
#include <LibURL/Parser.h>
#include <LibWebView/Application.h>
#include <LibWebView/ContextMenuRequest.h>
#include <LibWebView/Extension.h>
#include <LibWebView/ExtensionActions.h>
#include <LibWebView/ExtensionMenus.h>
#include <LibWebView/ExtensionPopup.h>
#include <LibWebView/ExtensionRegistry.h>
#include <LibWebView/ExtensionTabs.h>
#include <LibWebView/FileDownloader.h>
#include <LibWebView/HelperProcess.h>
#include <LibWebView/HeadlessWebView.h>
#include <LibWebView/Settings.h>
#include <LibWebView/URL.h>
#include <LibWebCommon/Loader/UserAgent.h>
#include <LibWebView/UserAgent.h>
#include <LibWebView/Utilities.h>
#include <LibWebView/WebContentPage.h>
#include <UI/SFOS/EmbeddedHost.h>
#include <UI/SFOS/MemoryGuard.h>

namespace Ladybird {

// The text's first bytes, at most that many of them, without half a character.
static StringView truncate_utf8(StringView text, size_t length)
{
    if (text.length() <= length)
        return text;
    while (length > 0 && (static_cast<u8>(text[length]) & 0xc0) == 0x80)
        --length;
    return text.substring_view(0, length);
}

// The phone's language as pages want it: LANG=fr_FR.utf8 gives fr-FR, then fr. Empty for C/POSIX or a language the
// engine has no data for, which leaves the engine's own default (en-US, en).
static Vector<String> phone_languages()
{
    auto locale = Core::Environment::get("LANG"sv).value_or({});
    if (auto end = locale.find_any_of(".@"sv); end.has_value())
        locale = locale.substring_view(0, *end);
    if (locale.is_empty() || locale == "C"sv || locale == "POSIX"sv)
        return {};

    Vector<String> languages;
    auto tag = MUST(MUST(String::from_utf8(locale)).replace("_"sv, "-"sv, ReplaceMode::All));
    if (Unicode::is_locale_available(tag))
        languages.append(tag);
    if (auto separator = locale.find('_'); separator.has_value()) {
        auto language = MUST(String::from_utf8(locale.substring_view(0, *separator)));
        if (Unicode::is_locale_available(language))
            languages.append(move(language));
    }
    return languages;
}

class Application final : public WebView::Application {
    WEB_VIEW_APPLICATION(Application)

public:
    // What the app is asked or told about extensions. EmbeddedViews, which talks to the app, sets these.
    Function<void(WebView::ExtensionInstallPrompt const&)> on_extension_install_prompt;
    Function<void(WebView::ExtensionPermissionPrompt const&)> on_extension_permission_prompt;
    Function<void(String const& title, String const& text)> on_extension_notice;
    Function<void()> on_extensions_change;
    Function<OwnPtr<WebView::ExtensionPopup>(WebView::ViewImplementation& owner_view, String extension_id)> on_create_extension_popup;
    Function<Optional<WebView::ViewImplementation&>(Web::HTML::ActivateTab, WebView::IsPrivate)> on_open_tab;

private:
    Application() = default;

    // Never hand off to an already running instance: an embedded engine belongs to the app that started it.
    virtual bool should_coordinate_browser_process() const override { return false; }

    // We only say how far the finger moved and when it lifted; the compositor makes the fling.
    virtual bool platform_reports_scroll_momentum() const override { return false; }

    // A new profile starts on the phone's language rather than English.
    virtual Vector<String> platform_preferred_languages() const override { return phone_languages(); }

    // NB: The app has the tabs, which it reports to extensions as one window (EmbeddedViews::report_window).
    virtual bool ui_places_tabs_in_windows() const override { return true; }
    virtual OwnPtr<WebView::ExtensionPopup> create_extension_popup(WebView::ViewImplementation& owner_view, String extension_id) override
    {
        if (!on_create_extension_popup)
            return {};
        return on_create_extension_popup(owner_view, move(extension_id));
    }
    virtual Optional<WebView::ViewImplementation&> open_blank_new_tab(Web::HTML::ActivateTab activate, WebView::ViewImplementation const* source, MayBePrivate may_be_private) const override
    {
        if (!on_open_tab)
            return {};
        auto is_private = may_be_private == MayBePrivate::Yes && source ? source->is_private() : WebView::IsPrivate::No;
        return on_open_tab(activate, is_private);
    }
    virtual void extensions_did_change() override
    {
        if (on_extensions_change)
            on_extensions_change();
    }
    // NB: Without an app to ask, upstream's answer stands: nothing is installed or granted.
    virtual void show_extension_install_prompt(WebView::ExtensionInstallPrompt const& prompt) override
    {
        if (on_extension_install_prompt)
            on_extension_install_prompt(prompt);
        else
            WebView::Application::show_extension_install_prompt(prompt);
    }
    virtual void show_extension_permission_prompt(WebView::ExtensionPermissionPrompt const& prompt) override
    {
        if (on_extension_permission_prompt)
            on_extension_permission_prompt(prompt);
        else
            WebView::Application::show_extension_permission_prompt(prompt);
    }
    virtual void show_extension_notice(String const& title, String const& text) override
    {
        if (on_extension_notice)
            on_extension_notice(title, text);
    }
};

// A HeadlessWebView already knows how to run a page without a toolkit. This one also hands its frames to the Silica
// app that shows them and turns one-finger touches into taps and scrolls.
class PresentedWebView final : public WebView::HeadlessWebView {
public:
    enum class TouchPhase {
        Down,
        Motion,
        Up,
        Cancel,
    };

    // A view for the app's tab, or, given a traversable, for one a page opened.
    static NonnullOwnPtr<PresentedWebView> create(Core::AnonymousBuffer theme, Gfx::IntSize size, double device_pixel_ratio, WebView::IsPrivate is_private, Optional<WebView::CanonicalTraversable&> traversable = {})
    {
        auto view = adopt_own(*new PresentedWebView(move(theme), size, device_pixel_ratio, is_private));
        MUST(view->initialize_tab(Web::HTML::VisibilityState::Visible, traversable));
        view->handle_resize();
        view->set_has_system_focus(true);
        return view;
    }

    // A view for the popup of an extension's toolbar button, which is part of the owner's tab rather than a tab.
    static NonnullOwnPtr<PresentedWebView> create_popup(Core::AnonymousBuffer theme, Gfx::IntSize size, double device_pixel_ratio, WebView::ViewImplementation& owner_view)
    {
        auto view = adopt_own(*new PresentedWebView(move(theme), size, device_pixel_ratio, WebView::IsPrivate::No));
        // NB: Both before the first page is prepared.
        view->m_is_extension_popup = true;
        view->set_owner_view(owner_view);
        MUST(view->initialize_tab(Web::HTML::VisibilityState::Visible));
        view->handle_resize();
        view->set_has_system_focus(true);
        return view;
    }

    Function<void(Gfx::LinuxDmaBufHandle const&, Gfx::IntSize painted_size)> on_present;
    Function<void(Vector<WebView::ExtensionMenu> const&)> on_extension_menu;

    // Asks the page for its context menu there, as a right click does; what extensions add to it comes back through
    // on_extension_menu. A page that keeps its context menu for itself keeps theirs too.
    void request_extension_menu(Gfx::IntPoint position)
    {
        m_expects_context_menu = true;
        for (auto type : { Web::MouseEvent::Type::MouseMove, Web::MouseEvent::Type::MouseDown, Web::MouseEvent::Type::MouseUp })
            send_mouse_event(type, position, Web::UIEvents::MouseButton::Secondary);
    }

    virtual void did_request_context_menu(WebView::ContextMenuRequest request) override
    {
        if (exchange(m_expects_context_menu, false) && on_extension_menu)
            on_extension_menu(request.extension_menus);
    }

    void resize(Gfx::IntSize size, double device_pixel_ratio)
    {
        m_device_pixel_ratio = device_pixel_ratio;
        reset_viewport_size(size.to_type<Web::DevicePixels>());
        traversable().for_each_hosting_page([&](WebView::WebContentPage& page) { send_screen_rect(page); });
    }

    void handle_touch(TouchPhase phase, int id, Gfx::IntPoint position)
    {
        using enum TouchPhase;
        keep_full_frame_rate();

        if (phase == Down) {
            if (m_active_touch.has_value())
                return;
            m_active_touch = id;
            m_touch_start = m_touch_last = position;
            m_is_scrolling = false;
            // NB: A page in fullscreen has nothing to scroll, and its player's controls are pressed and dragged (a seek
            //     bar): there the finger is the mouse, its button held from the moment it touches until it lifts.
            //     Touches there wait on a bug of Ladybird's: hit testing does not go inside the fullscreen element.
            m_touch_is_mouse = is_page_fullscreen;
            if (m_touch_is_mouse) {
                send_mouse_event(Web::MouseEvent::Type::MouseMove, position);
                send_mouse_event(Web::MouseEvent::Type::MouseDown, position);
                m_mouse_held = true;
                return;
            }
            ++m_touch_serial;
            m_touch_may_scroll = true;
            m_touch_scroll_took = false;
            m_touch_pointer_down = s_touch_events;
            m_touch_pointer_id = s_next_touch_pointer_id++;
            if (m_touch_pointer_down)
                send_touch_pointer_event(Web::MouseEvent::Type::MouseDown, position);
            return;
        }
        if (m_active_touch != id)
            return;

        if (m_touch_is_mouse) {
            if (phase == Motion) {
                m_touch_last = position;
                send_mouse_event(Web::MouseEvent::Type::MouseMove, position);
                return;
            }
            m_active_touch.clear();
            m_touch_is_mouse = false;
            m_mouse_held = false;
            // A cancelled touch (a second finger came) lets go of the button where the finger last was.
            send_mouse_event(Web::MouseEvent::Type::MouseUp, phase == Cancel ? m_touch_last : position);
            return;
        }

        if (phase == Motion) {
            if (m_touch_pointer_down)
                send_touch_pointer_event(Web::MouseEvent::Type::MouseMove, position);
            auto travelled = position - m_touch_start;
            if (!m_is_scrolling && m_touch_may_scroll && max(abs(travelled.x()), abs(travelled.y())) > touch_slop)
                m_is_scrolling = true;
            if (m_is_scrolling && m_touch_may_scroll) {
                // The content follows the finger, so it scrolls the opposite way.
                send_scroll_step(position, m_touch_last - position, Web::ScrollGesturePhase::Ongoing);
                m_touch_last = position;
            }
            return;
        }

        m_active_touch.clear();
        // NB: The engine makes a tap of the touch that ends: its mouse events and its click, unless the page
        //     cancelled them. A finger that lifts while it scrolls, before the page said whether it may (a flick), is
        //     cancelled rather than lifted, so that it makes no tap.
        if (m_touch_pointer_down) {
            m_touch_pointer_down = false;
            bool cancel = phase == Cancel || (m_is_scrolling && m_touch_may_scroll);
            send_touch_pointer_event(cancel ? Web::MouseEvent::Type::MouseCancel : Web::MouseEvent::Type::MouseUp, position);
        }
        bool was_tap = !m_is_scrolling;
        end_scroll(position, phase != Cancel);
        if (!s_touch_events && phase == Up && was_tap)
            send_tap(position);
    }

    // NB: The compositor flings a gesture by the speed of its steps when it ends, whether or not they scrolled. A
    //     finger the page kept (it cancelled a touchstart or a touchmove, or touch-action keeps it) scrolled nothing,
    //     and its gesture ends without the step that would fling it.
    void end_scroll(Gfx::IntPoint position, bool may_fling = true)
    {
        if (may_fling && m_is_scrolling && m_touch_may_scroll)
            send_scroll_step(position, {}, Web::ScrollGesturePhase::Ended);
        m_is_scrolling = false;
    }

    // The page has handled an input event. The first scroll step of a finger tells whether the finger scrolls.
    void touch_event_finished(Web::MouseEvent const& event, Web::EventResult result)
    {
        if (event.type != Web::MouseEvent::Type::MouseWheel || !event.is_touch_scroll
            || event.scroll_gesture_phase == Web::ScrollGesturePhase::Ended || m_touch_scroll_steps_awaiting_page.is_empty())
            return;
        auto serial = m_touch_scroll_steps_awaiting_page.take_first();
        if (serial != m_touch_serial)
            return;
        // A cancelled touchstart or touchmove, or a touch-action that allows no panning this way (a map's), keeps the
        // finger from scrolling from then on.
        if (result == Web::EventResult::Cancelled) {
            m_touch_may_scroll = false;
            return;
        }
        if (result == Web::EventResult::Dropped || m_touch_scroll_took)
            return;
        // https://w3c.github.io/pointerevents/#the-pointercancel-event
        // The finger scrolls: its pointer is cancelled, as in other browsers, and it makes no tap.
        m_touch_scroll_took = true;
        if (m_touch_pointer_down && m_active_touch.has_value()) {
            m_touch_pointer_down = false;
            send_touch_pointer_event(Web::MouseEvent::Type::MouseCancel, m_touch_last);
        }
    }

    // A page that went away (a crash, another document) answers none of the steps it was sent.
    void forget_scroll_steps() { m_touch_scroll_steps_awaiting_page.clear(); }

    // Every page that comes to host the tab, also after a cross-site navigation moved it to another process.
    Function<void(WebView::WebContentPage&)> on_prepare_page;
    // Whether the tab can go back or forward has changed.
    Function<void(bool can_go_back, bool can_go_forward)> on_history_change;
    Gfx::IntSize size() const { return viewport_size().to_type<int>(); }
    bool desktop_mode { false };
    bool is_shown { true };
    bool plays_audio { false };
    bool holds_wake_lock { false };
    bool is_page_fullscreen { false };

    // Pages animate at the full rate while someone uses them, and at idle_frames_per_second once nobody has touched
    // the page for a while: an animation that loops for ever (Wikipedia's pulsating dot) then costs a third as much.
    // Media that plays sound and fullscreen pages keep the full rate.
    void keep_full_frame_rate()
    {
        if (m_idle_frame_rate)
            set_frame_rate(s_refresh_rate);
        m_idle_frame_rate = false;
        m_idle_timer->restart();
    }

    void handle_pinch(Gfx::IntPoint position, double scale)
    {
        if (scale <= 0)
            return;
        Web::PinchEvent event {};
        event.position = position.to_type<Web::DevicePixels>();
        event.scale_delta = scale - 1.0;
        enqueue_input_event(move(event));
    }

private:
    // A finger has to travel this far, in device pixels, before a touch becomes a scroll rather than a tap.
    static constexpr int touch_slop = 24;
    // How wide a fingertip's contact is, in device pixels.
    static constexpr double finger_width = 24;

    PresentedWebView(Core::AnonymousBuffer theme, Gfx::IntSize size, double device_pixel_ratio, WebView::IsPrivate is_private)
        : WebView::HeadlessWebView(move(theme), size.to_type<Web::DevicePixels>(), is_private)
    {
        m_device_pixel_ratio = device_pixel_ratio;
        // NB: Before the first page is prepared, which hands the rate to WebContent and the Compositor.
        m_maximum_frames_per_second = s_refresh_rate;
        m_idle_timer = Core::Timer::create_single_shot(AK::Duration::from_milliseconds(idle_after_milliseconds), [this] { enter_idle_frame_rate(); });
        m_idle_timer->start();
        m_frame_timer.start();
        on_ready_to_paint = [this] { present(); };
    }

    // The view tells its interface that something it shows of the view may have changed; of those, the app shows
    // whether the tab can go back and forward.
    virtual void did_change_state() override
    {
        WebView::HeadlessWebView::did_change_state();
        if (m_reported_can_go_back == can_navigate_back() && m_reported_can_go_forward == can_navigate_forward())
            return;
        m_reported_can_go_back = can_navigate_back();
        m_reported_can_go_forward = can_navigate_forward();
        if (on_history_change)
            on_history_change(m_reported_can_go_back, m_reported_can_go_forward);
    }

    // Runs for the tab's page and for every process hosting one of its cross-site frames.
    virtual void prepare_page_for_navigable(WebView::WebContentPage& page) override
    {
        WebView::HeadlessWebView::prepare_page_for_navigable(page);
        // The Compositor paces the page by the display's rate, which it only learns from the view (60 otherwise).
        WebView::Application::the().update_compositor_display_metadata(page.compositor_context_id(), display_id(), m_maximum_frames_per_second, {});
        send_screen_rect(page);
        if (on_prepare_page)
            on_prepare_page(page);
    }

    // The browser fills the phone's screen, so the view is the screen, turned as the view is. Without this pages see
    // the engine's default (1920x1080 device pixels, 768x432 here), and players that size their fullscreen video by
    // screen.width/height (YouTube) show a part of it, magnified.
    void send_screen_rect(WebView::WebContentPage& page)
    {
        Vector<Web::DevicePixelRect> screen_rects;
        screen_rects.append(Web::DevicePixelRect({}, viewport_size()));
        // The system keeps nothing of the screen for itself while the browser is in front.
        page.async_update_screen_rects(screen_rects, screen_rects, 0);
    }

    void present()
    {
        // NB: Only a frame of the front backing store: the one kept as a backup while a page is replaced has been
        //     shown already.
        if (!backing_stores().has_usable_front_bitmap() || !on_present)
            return;
        auto frame = backing_stores().displayed_frame();
        if (!frame.has_value() || !frame->shared_image_buffer)
            return;
        auto const* dmabuf = frame->shared_image_buffer->linux_dmabuf_handle();
        if (!dmabuf)
            return;
        on_present(*dmabuf, frame->size);

        ++m_frames_presented;
        if (auto elapsed = m_frame_timer.elapsed_milliseconds(); elapsed >= 1000) {
            if (s_log_frame_rate)
                warnln("iroise: {} fps", m_frames_presented * 1000 / elapsed);
            m_frames_presented = 0;
            m_frame_timer.start();
        }
    }

    // Without touch events (IROISE_TOUCH_EVENTS=0), a tap is a mouse's click.
    void send_tap(Gfx::IntPoint position)
    {
        send_mouse_event(Web::MouseEvent::Type::MouseMove, position);
        send_mouse_event(Web::MouseEvent::Type::MouseDown, position);
        send_mouse_event(Web::MouseEvent::Type::MouseUp, position);
    }

    // A finger is a pointer of type "touch": the engine fires its pointer and touch events, and the tap it makes.
    // https://w3c.github.io/pointerevents/#pointerevent-interface
    void send_touch_pointer_event(Web::MouseEvent::Type type, Gfx::IntPoint position)
    {
        Web::MouseEvent event {};
        event.type = type;
        event.position = position.to_type<Web::DevicePixels>();
        event.screen_position = position.to_type<Web::DevicePixels>();
        bool down = type == Web::MouseEvent::Type::MouseDown || type == Web::MouseEvent::Type::MouseMove;
        if (type == Web::MouseEvent::Type::MouseDown || type == Web::MouseEvent::Type::MouseUp) {
            event.button = Web::UIEvents::MouseButton::Primary;
            event.click_count = 1;
        }
        if (down)
            event.buttons = Web::UIEvents::MouseButton::Primary;
        Web::PointerProperties properties;
        properties.pointer_id = m_touch_pointer_id;
        properties.pointer_type = Web::PointerType::Touch;
        // NB: The panel reports no contact size or pressure: a fingertip, and the 0.5 of a pointer without pressure.
        properties.width = properties.height = finger_width / m_device_pixel_ratio;
        properties.pressure = down ? 0.5 : 0;
        event.pointer_data = Web::PointerInputData { properties };
        enqueue_input_event(move(event));
    }

    // A step of a finger's scroll, which fires no wheel event: the page's touch events and touch-action decide it
    // (patches/0021).
    void send_scroll_step(Gfx::IntPoint position, Gfx::IntPoint delta, Web::ScrollGesturePhase phase)
    {
        Web::MouseEvent event {};
        event.type = Web::MouseEvent::Type::MouseWheel;
        event.position = position.to_type<Web::DevicePixels>();
        event.screen_position = position.to_type<Web::DevicePixels>();
        // NB: Wheel deltas are in CSS pixels; touches arrive in device pixels.
        event.wheel_delta_x = delta.x() / m_device_pixel_ratio;
        event.wheel_delta_y = delta.y() / m_device_pixel_ratio;
        event.wheel_delta_precision = Web::WheelDeltaPrecision::Precise;
        event.scroll_gesture_phase = phase;
        event.is_touch_scroll = true;
        // NB: The step that ends a gesture may go to a fling in the Compositor, which answers nothing: it is not
        //     waited for, or every answer after it would be taken for an older touch's.
        if (phase != Web::ScrollGesturePhase::Ended)
            m_touch_scroll_steps_awaiting_page.append(m_touch_serial);
        enqueue_input_event(move(event));
    }

    void send_mouse_event(Web::MouseEvent::Type type, Gfx::IntPoint position, Web::UIEvents::MouseButton button = Web::UIEvents::MouseButton::Primary)
    {
        auto is_button_event = type == Web::MouseEvent::Type::MouseDown || type == Web::MouseEvent::Type::MouseUp;
        Web::MouseEvent event {};
        event.type = type;
        event.position = position.to_type<Web::DevicePixels>();
        event.screen_position = position.to_type<Web::DevicePixels>();
        if (is_button_event) {
            event.button = button;
            event.click_count = 1;
        }
        if (type == Web::MouseEvent::Type::MouseDown || (type == Web::MouseEvent::Type::MouseMove && m_mouse_held))
            event.buttons = button;
        enqueue_input_event(move(event));
    }

    static inline bool s_log_frame_rate = Core::Environment::has("LADYBIRD_SFOS_LOG_FPS"sv);
    // IROISE_TOUCH_EVENTS=0 leaves pages without touch events, as Iroise was before them.
    static inline bool s_touch_events = Core::Environment::get("IROISE_TOUCH_EVENTS"sv).value_or({}) != "0"sv;
    // The screen's refresh rate, as the app found it; the engine assumes 60 otherwise.
    static inline double s_refresh_rate = [] {
        auto rate = Core::Environment::get("LADYBIRD_SFOS_REFRESH_RATE"sv).value_or({}).to_number<double>();
        return rate.has_value() && *rate >= 30 && *rate <= 240 ? *rate : 60.0;
    }();

    Optional<int> m_active_touch;
    Gfx::IntPoint m_touch_start;
    Gfx::IntPoint m_touch_last;
    bool m_is_scrolling { false };
    // Which touch this is, and the scroll steps sent that the page has yet to finish, by the touch each was of.
    u64 m_touch_serial { 0 };
    Vector<u64> m_touch_scroll_steps_awaiting_page;
    // The touch scrolls unless the page keeps it; once a step of it scrolled, it is a scroll and not the page's.
    bool m_touch_may_scroll { true };
    bool m_touch_scroll_took { false };
    // The touch's pointer is down in the page, and neither lifted nor cancelled by a scroll.
    bool m_touch_pointer_down { false };
    // NB: The mouse is pointer 0; every touch is a pointer of its own.
    i32 m_touch_pointer_id { 2 };
    static inline i32 s_next_touch_pointer_id { 2 };
    // This touch is passed on as a mouse with its button held (see handle_touch).
    bool m_touch_is_mouse { false };
    bool m_mouse_held { false };
    bool m_expects_context_menu { false };

    void enter_idle_frame_rate()
    {
        if (s_idle_frames_per_second <= 0 || s_idle_frames_per_second >= s_refresh_rate || plays_audio || is_page_fullscreen) {
            m_idle_timer->restart();
            return;
        }
        m_idle_frame_rate = true;
        set_frame_rate(s_idle_frames_per_second);
    }

    // The rate paces the Compositor's animations and the pages' animation frames, in the tab's page and in every
    // process hosting one of its cross-site frames.
    void set_frame_rate(double frames_per_second)
    {
        m_maximum_frames_per_second = frames_per_second;
        traversable().for_each_hosting_page([&](WebView::WebContentPage& page) {
            page.async_set_maximum_frames_per_second(frames_per_second);
            WebView::Application::the().update_compositor_display_metadata(page.compositor_context_id(), display_id(), frames_per_second, {});
        });
    }

    static constexpr int idle_after_milliseconds = 3000;
    // IROISE_IDLE_FPS: the rate of a page nobody uses (30; 0 keeps the full rate).
    static inline double s_idle_frames_per_second = [] {
        auto rate = Core::Environment::get("IROISE_IDLE_FPS"sv).value_or({}).to_number<double>();
        return rate.has_value() && *rate >= 0 ? *rate : 30.0;
    }();
    RefPtr<Core::Timer> m_idle_timer;
    bool m_idle_frame_rate { false };

    Core::ElapsedTimer m_frame_timer;
    i64 m_frames_presented { 0 };

    bool m_reported_can_go_back { false };
    bool m_reported_can_go_forward { false };
};

static ErrorOr<Core::AnonymousBuffer> load_theme()
{
    auto theme_path = LexicalPath::join(WebView::s_ladybird_resource_root, "themes"sv, "Default.ini"sv);
    return Gfx::load_system_theme(theme_path.string());
}

// Positions come from the app, which reads the phone's location service. One provider serves every view; the
// views only ask it for pages the user let have their location (see EmbeddedViews::create_view).
class AppGeolocationProvider final : public Core::GeolocationProvider {
public:
    AK_ALLOC_WITH_KMALLOC;

    static inline EmbeddedHost* s_host { nullptr };
    static inline AppGeolocationProvider* s_the { nullptr };

    static ErrorOr<NonnullOwnPtr<Core::GeolocationProvider>> create() { return adopt_nonnull_own_or_enomem(new (nothrow) AppGeolocationProvider); }
    static bool is_available() { return true; }

    AppGeolocationProvider() { s_the = this; }
    virtual ~AppGeolocationProvider() override { s_the = nullptr; }

    virtual ErrorOr<RequestId, Core::GeolocationError> request_current_position(SuccessCallback on_success, ErrorCallback on_error) override
    {
        return start(move(on_success), move(on_error), false);
    }
    virtual ErrorOr<WatchId, Core::GeolocationError> start_watching_position(SuccessCallback on_success, ErrorCallback on_error) override
    {
        return start(move(on_success), move(on_error), true);
    }
    virtual void cancel_current_position_request(RequestId id) override { stop(id); }
    virtual void stop_watching_position(WatchId id) override { stop(id); }

    void position_arrived(i32 id, i32 error, StringView text)
    {
        // NB: Out of the map while it is called back: the page may stop the very request it is told about.
        auto request = m_requests.take(static_cast<u64>(id));
        if (!request.has_value())
            return;
        auto& callbacks = *request;
        m_delivering = static_cast<u64>(id);
        m_delivering_stopped = false;
        if (error) {
            auto type = error == 1 ? Core::GeolocationError::Type::PermissionDenied
                : error == 3       ? Core::GeolocationError::Type::Timeout
                                   : Core::GeolocationError::Type::PositionUnavailable;
            callbacks.on_error({ type, {} });
        } else if (auto json = JsonValue::from_string(text); !json.is_error() && json.value().is_object()) {
            auto const& position = json.value().as_object();
            Core::GeolocationCoordinates coordinates;
            coordinates.latitude = position.get_double_with_precision_loss("latitude"sv).value_or(0);
            coordinates.longitude = position.get_double_with_precision_loss("longitude"sv).value_or(0);
            coordinates.accuracy = position.get_double_with_precision_loss("accuracy"sv).value_or(0);
            coordinates.altitude = position.get_double_with_precision_loss("altitude"sv);
            coordinates.altitude_accuracy = position.get_double_with_precision_loss("altitudeAccuracy"sv);
            coordinates.heading = position.get_double_with_precision_loss("heading"sv);
            coordinates.speed = position.get_double_with_precision_loss("speed"sv);
            callbacks.on_success(coordinates);
        } else {
            // NB: Every request gets an answer, or the page waits on it for good.
            callbacks.on_error({ Core::GeolocationError::Type::PositionUnavailable, {} });
        }
        if (callbacks.is_watch && !m_delivering_stopped)
            m_requests.set(static_cast<u64>(id), move(callbacks));
        m_delivering = 0;
    }

private:
    struct Callbacks {
        SuccessCallback on_success;
        ErrorCallback on_error;
        bool is_watch { false };
    };

    ErrorOr<u64, Core::GeolocationError> start(SuccessCallback on_success, ErrorCallback on_error, bool is_watch)
    {
        if (!s_host)
            return Core::GeolocationError { Core::GeolocationError::Type::PositionUnavailable, {} };
        auto id = m_next_id++;
        m_requests.set(id, Callbacks { move(on_success), move(on_error), is_watch });
        s_host->send_numbers(0, LB_EMBED_GEOLOCATION_START, static_cast<i32>(id), is_watch);
        return id;
    }

    void stop(u64 id)
    {
        bool known = m_requests.remove(id);
        if (id == m_delivering) {
            m_delivering_stopped = true;
            known = true;
        }
        if (known && s_host)
            s_host->send_numbers(0, LB_EMBED_GEOLOCATION_STOP, static_cast<i32>(id));
    }

    HashMap<u64, Callbacks> m_requests;
    u64 m_next_id { 1 };
    u64 m_delivering { 0 };
    bool m_delivering_stopped { false };
};

// A Silica app shows our frames and sends us input over a socket. It has one view per tab.
class AppExtensionPopup final : public WebView::ExtensionPopup {
public:
    AK_ALLOC_WITH_KMALLOC;

    AppExtensionPopup(u64 owner_view_id, String extension_id, NonnullOwnPtr<PresentedWebView> view,
        Function<void(Gfx::IntSize)> on_size, Function<void()> on_gone)
        : ExtensionPopup(owner_view_id, move(extension_id))
        , m_view(move(view))
        , m_on_size(move(on_size))
        , m_on_gone(move(on_gone))
    {
        attach_to_view();
    }
    virtual ~AppExtensionPopup() override { m_on_gone(); }

    virtual WebView::ViewImplementation& view() override { return *m_view; }

private:
    virtual void did_resize(Gfx::IntSize size) override { m_on_size(size); }
    // NB: The app shows the popup as soon as it is made (create_popup), so there is nothing left to show.
    virtual void did_become_ready_to_show() override { }

    NonnullOwnPtr<PresentedWebView> m_view;
    Function<void(Gfx::IntSize)> m_on_size;
    Function<void()> m_on_gone;
};

class EmbeddedViews final : private WebView::FileDownloaderObserver {
public:
    explicit EmbeddedViews(EmbeddedHost& host, Core::AnonymousBuffer theme)
        : m_host(host)
        , m_theme(move(theme))
    {
        m_host.on_message = [this](lb_embed_header const& header, StringView text) { handle(header, text); };
        apply_user_scripts();
        connect_extensions();
    }

    // Whether any page is on screen.
    bool any_shown() const
    {
        for (auto const& it : m_views) {
            if (it.value->is_shown)
                return true;
        }
        return false;
    }

    ~EmbeddedViews()
    {
        // NB: The application outlives us; nothing of its may call back into what is going away.
        WebView::Application::the().close_all_extension_popups();
        WebView::ExtensionTabs::set_ui_window_request_handler({});
        auto& application = static_cast<Application&>(WebView::Application::the());
        application.on_extensions_change = {};
        application.on_extension_notice = {};
        application.on_extension_install_prompt = {};
        application.on_extension_permission_prompt = {};
        application.on_create_extension_popup = {};
        application.on_open_tab = {};
    }

private:
    // The engine saves downloads itself; the app lists them and shows how far along they are.
    virtual void download_added(WebView::FileDownloader::Download const& download) override
    {
        // NB: Downloads from earlier runs are restored at start-up, finished ones included. Only what starts now
        //     is news. A private tab's download is shown too: its file is the user's to see and to stop, and the
        //     app keeps no list of downloads beyond the run.
        if (download.status != WebView::FileDownloader::DownloadStatus::InProgress)
            return;
        m_reported_downloads.set(download.id, MonotonicTime::now());
        report_download(download);
    }

    virtual void download_updated(WebView::FileDownloader::Download const& download) override
    {
        auto last_report = m_reported_downloads.get(download.id);
        if (!last_report.has_value())
            return;
        // NB: Progress arrives with every piece of the file that does; a few reports a second are plenty.
        auto now = MonotonicTime::now();
        if (WebView::FileDownloader::status_is_active(download.status)) {
            if (now - *last_report < AK::Duration::from_milliseconds(250))
                return;
            m_reported_downloads.set(download.id, now);
        } else {
            m_reported_downloads.remove(download.id);
        }
        report_download(download);
    }

    void report_download(WebView::FileDownloader::Download const& download)
    {
        using enum WebView::FileDownloader::DownloadStatus;
        auto status = LB_EMBED_DOWNLOAD_IN_PROGRESS;
        if (download.status == Completed)
            status = LB_EMBED_DOWNLOAD_COMPLETED;
        else if (download.status == Canceled)
            status = LB_EMBED_DOWNLOAD_CANCELLED;
        else if (download.status == Failed)
            status = LB_EMBED_DOWNLOAD_FAILED;

        JsonObject state;
        // NB: A data: link's address is the file itself; the whole of it would not fit in the report.
        auto url = download.url.serialize();
        state.set("url"sv, MUST(String::from_utf8(truncate_utf8(url.bytes_as_string_view(), 64 * KiB))));
        state.set("path"sv, String::from_utf8_with_replacement_character(download.destination.string()));
        state.set("received"sv, download.downloaded_size);
        state.set("total"sv, download.total_size.has_value() ? static_cast<i64>(*download.total_size) : -1);
        state.set("error"sv, download.error.value_or({}));
        auto text = state.serialized();

        m_host.send_text(0, LB_EMBED_DOWNLOAD, text.bytes_as_string_view(), static_cast<i32>(download.id), status);
    }

    static JsonArray string_array(Vector<String> const& strings)
    {
        JsonArray array;
        for (auto const& string : strings)
            array.must_append(string);
        return array;
    }

    void connect_extensions()
    {
        auto& application = static_cast<Application&>(WebView::Application::the());
        // NB: Upstream deletes what the user removes only in a browser that owns its profile, which it takes one that
        //     coordinates with other processes to be. The embedded engine does not, yet the profile is its alone.
        Vector<String> warnings;
        (void)WebView::Application::extension_registry().prepare_installed_for_start(WebView::ProfileOwnership::Owner, warnings);
        for (auto const& warning : warnings)
            warnln("iroise: installed extensions: {}", warning);

        application.on_extensions_change = [this] { send_extensions(); };
        application.on_extension_notice = [this](String const& title, String const& text) { send_extension_notice(title, text); };
        application.on_create_extension_popup = [this](WebView::ViewImplementation& owner_view, String extension_id) {
            return create_popup(owner_view, move(extension_id));
        };
        application.on_open_tab = [this](Web::HTML::ActivateTab activate, WebView::IsPrivate is_private) -> Optional<WebView::ViewImplementation&> {
            // NB: The new tab is laid out like the one on screen; the app sends its own size once it has it.
            Gfx::IntSize size { 1080, 2000 };
            double device_pixel_ratio = 2.5;
            if (auto current = m_views.get(m_current_view); current.has_value()) {
                size = (*current)->size();
                device_pixel_ratio = (*current)->device_pixel_ratio();
            }
            auto id = m_next_engine_view++;
            auto& view = add_view(id, PresentedWebView::create(m_theme, size, device_pixel_ratio, is_private));
            m_host.send_numbers(id, LB_EMBED_NEW_VIEW, activate == Web::HTML::ActivateTab::Yes, is_private == WebView::IsPrivate::Yes);
            return view;
        };
        // What extensions ask of the tabs. The app has one window, so little of it can be done.
        WebView::ExtensionTabs::set_ui_window_request_handler([this](WebView::WindowRequest const& request) {
            Optional<String> error = "Not supported by this browser"_string;
            if (request.kind == WebView::WindowRequest::Kind::ActivateTab && request.view_id.has_value()) {
                for (auto const& [id, view] : m_views) {
                    if (view->view_id() != *request.view_id)
                        continue;
                    m_current_view = id;
                    m_host.send_numbers(id, LB_EMBED_ACTIVATE_VIEW, 0);
                    error = {};
                }
            }
            // NB: Answered after the window that changed was reported, and not from within the request.
            Core::deferred_invoke([this, id = request.id, error = move(error)] {
                report_window();
                WebView::ExtensionTabs::window_request_done(id, error, {});
            });
        });
        application.on_extension_install_prompt = [this](WebView::ExtensionInstallPrompt const& prompt) {
            auto groups = prompt.groups;
            groups.extend(prompt.kept_groups);
            JsonObject question;
            question.set("title"sv, prompt.title);
            question.set("version"sv, prompt.version_line);
            question.set("intro"sv, prompt.intro);
            question.set("notice"sv, prompt.notice);
            send_extension_prompt(prompt.request_id, LB_EMBED_EXTENSION_PROMPT_INSTALL, move(question), groups);
        };
        application.on_extension_permission_prompt = [this](WebView::ExtensionPermissionPrompt const& prompt) {
            JsonObject question;
            question.set("title"sv, prompt.title);
            question.set("intro"sv, prompt.intro);
            send_extension_prompt(prompt.request_id, LB_EMBED_EXTENSION_PROMPT_PERMISSION, move(question), prompt.groups);
        };
    }

    // One flat list: an item with items below it is no action of its own, and names them.
    void send_extension_menu(u32 id, Vector<WebView::ExtensionMenu> const& menus)
    {
        JsonArray list;
        for (auto const& menu : menus) {
            HashMap<u64, WebView::ExtensionMenuItem const*> items;
            HashTable<u64> parents;
            for (auto const& item : menu.items) {
                items.set(item.id, &item);
                if (item.parent_id.has_value())
                    parents.set(*item.parent_id);
            }
            for (auto const& item : menu.items) {
                if (item.type == "separator"sv || parents.contains(item.id))
                    continue;
                auto title = item.title;
                for (auto parent = item.parent_id; parent.has_value();) {
                    auto found = items.get(*parent);
                    if (!found.has_value())
                        break;
                    title = MUST(String::formatted("{} › {}", (*found)->title, title));
                    parent = (*found)->parent_id;
                }
                if (item.checked)
                    title = MUST(String::formatted("✓ {}", title));
                JsonObject entry;
                entry.set("id"sv, String::number(item.id));
                entry.set("title"sv, title);
                entry.set("extension"sv, menu.extension_name);
                entry.set("enabled"sv, item.enabled);
                list.must_append(move(entry));
            }
        }
        if (list.is_empty())
            return;
        auto serialized = list.serialized();
        m_host.send_text(id, LB_EMBED_CONTEXT_MENU_ITEMS, serialized.bytes_as_string_view());
    }

    void send_extension_notice(String const& title, String const& text)
    {
        JsonObject notice;
        notice.set("title"sv, title);
        notice.set("text"sv, text);
        auto serialized = notice.serialized();
        m_host.send_text(0, LB_EMBED_EXTENSION_NOTICE, serialized.bytes_as_string_view());
    }

    // Extensions see a view as a tab only once a window holds it: the app's tabs make up one window. Tabs the app has
    // let go of (WebContainer's discarding) are not in it.
    void report_window()
    {
        Vector<u32> ids;
        for (auto const& [id, view] : m_views) {
            if (view->is_private() == WebView::IsPrivate::No)
                ids.append(id);
        }
        // NB: Numbers are given out in the order the tabs were opened; the app's own order is not known here.
        quick_sort(ids);

        WebView::WindowReport report;
        report.window_key = 1;
        report.is_focused = true;
        for (auto id : ids) {
            auto& view = **m_views.get(id);
            if (id == m_current_view) {
                report.current_index = report.view_ids.size();
                report.bounds = { {}, view.size() };
            }
            report.view_ids.append(view.view_id());
        }
        (void)WebView::ExtensionTabs::window_did_report(report);
    }

    OwnPtr<WebView::ExtensionPopup> create_popup(WebView::ViewImplementation& owner_view, String extension_id)
    {
        auto id = m_next_engine_view++;
        auto dpr = owner_view.device_pixel_ratio();
        auto width = static_cast<PresentedWebView&>(owner_view).size().width();
        auto height = static_cast<int>(300 * dpr);
        auto view = PresentedWebView::create_popup(m_theme, { width, height }, dpr, owner_view);
        connect_view(id, *view);
        m_popup_views.set(id, view.ptr());
        m_popup_owners.set(id, owner_view.view_id());
        m_host.send_numbers(id, LB_EMBED_EXTENSION_POPUP, 1, height);
        return make<AppExtensionPopup>(
            owner_view.view_id(), move(extension_id), move(view),
            [this, id, dpr](Gfx::IntSize size) {
                // NB: CSS pixels, of the page's asking; the app caps it to the screen.
                m_host.send_numbers(id, LB_EMBED_EXTENSION_POPUP, 1, static_cast<int>(size.height() * dpr));
            },
            [this, id] {
                m_popup_views.remove(id);
                m_popup_owners.remove(id);
                m_select_requests.remove(id);
                m_host.send_numbers(id, LB_EMBED_EXTENSION_POPUP, 0);
            });
    }

    // Closes the popup that is this view, or that is part of this view's tab.
    void close_popup_of(u32 id)
    {
        if (auto owner = m_popup_owners.get(id); owner.has_value()) {
            WebView::Application::the().close_extension_popup(*owner);
            return;
        }
        if (auto view = m_views.get(id); view.has_value())
            WebView::Application::the().close_extension_popup((*view)->view_id());
    }

    void send_extension_prompt(u64 request_id, lb_embed_extension_prompt kind, JsonObject question, Vector<WebView::ExtensionPermissionGroup> const& groups)
    {
        JsonArray list;
        for (auto const& group : groups) {
            JsonObject entry;
            entry.set("heading"sv, group.heading);
            entry.set("lines"sv, string_array(group.lines));
            list.must_append(move(entry));
        }
        question.set("groups"sv, move(list));
        auto serialized = question.serialized();
        m_host.send_text(0, LB_EMBED_EXTENSION_PROMPT, serialized.bytes_as_string_view(), static_cast<i32>(request_id), kind);
    }

    void send_extensions()
    {
        auto& registry = WebView::Application::extension_registry();
        JsonArray list;
        for (auto const& extension : registry.installed()) {
            if (extension.removed)
                continue;
            JsonObject entry;
            entry.set("id"sv, extension.id);
            entry.set("name"sv, extension.name);
            entry.set("version"sv, extension.version);
            entry.set("enabled"sv, extension.enabled);
            entry.set("loaded"sv, extension.is_loaded);
            JsonArray permissions;
            if (auto groups = registry.installed_permissions(extension.id); !groups.is_error()) {
                for (auto const& group : groups.value()) {
                    for (auto const& line : group.lines)
                        permissions.must_append(line);
                }
            }
            entry.set("permissions"sv, move(permissions));
            auto loaded = extension.is_loaded ? registry.find_by_id(extension.id) : RefPtr<WebView::Extension> {};
            entry.set("hasAction"sv, loaded && loaded->action_namespace().has_value());
            entry.set("hasOptions"sv, loaded && loaded->options_url().has_value());
            list.must_append(move(entry));
        }
        auto serialized = list.serialized();
        m_host.send_text(0, LB_EMBED_EXTENSIONS, serialized.bytes_as_string_view());
    }

    void start_download(StringView url_text, WebView::IsPrivate is_private)
    {
        auto url = WebView::sanitize_url(url_text);
        if (!url.has_value())
            return;
        auto name = url->basename();
        if (name.is_empty())
            name = "download"sv;
        auto destination = WebView::Application::the().default_path_for_downloaded_file(name);
        if (destination.is_error()) {
            warnln("iroise: nowhere to save {}: {}", *url, destination.error());
            return;
        }
        WebView::Application::the().file_downloader().download_file(is_private, *url, destination.release_value());
    }

private:
    void create_view(u32 id, Gfx::IntSize size, double device_pixel_ratio, WebView::IsPrivate is_private)
    {
        if (m_views.contains(id) || size.is_empty() || id >= LB_EMBED_FIRST_ENGINE_VIEW)
            return;
        add_view(id, PresentedWebView::create(m_theme, size, device_pixel_ratio, is_private));
    }

    PresentedWebView& add_view(u32 id, NonnullOwnPtr<PresentedWebView> view)
    {
        connect_view(id, *view);
        auto& added = *view;
        m_views.set(id, move(view));
        // NB: Later, as a page opening a window has yet to hear the new view's handle.
        Core::deferred_invoke([this] { report_window(); });
        return added;
    }

    void connect_view(u32 id, PresentedWebView& view_reference)
    {
        auto* view = &view_reference;
        auto* raw_view = view;
        view->on_activate_tab = [this, id] { m_host.send_numbers(id, LB_EMBED_ACTIVATE_VIEW, 0); };
        view->on_activate_tab_and_window = [this, id] { m_host.send_numbers(id, LB_EMBED_ACTIVATE_VIEW, 0); };

        // A page opening a window gets a view of its own, which the app shows as a new tab.
        view->on_new_web_view = [this, raw_view](Web::HTML::ActivateTab activate, Web::HTML::WebViewHints, WebView::CanonicalTraversable& traversable) -> String {
            auto child_id = m_next_engine_view++;
            auto& child = add_view(child_id, PresentedWebView::create(m_theme, raw_view->size(), raw_view->device_pixel_ratio(), raw_view->is_private(), traversable));
            m_host.send_numbers(child_id, LB_EMBED_NEW_VIEW, activate == Web::HTML::ActivateTab::Yes, raw_view->is_private() == WebView::IsPrivate::Yes);
            return child.handle();
        };
        view->on_close = [this, id] { m_host.send_numbers(id, LB_EMBED_CLOSE_VIEW, 0); };
        view->on_extension_menu = [this, id](Vector<WebView::ExtensionMenu> const& menus) { send_extension_menu(id, menus); };

        view->on_present = [this, id](Gfx::LinuxDmaBufHandle const& dmabuf, Gfx::IntSize painted_size) {
            m_host.send_frame(id, dmabuf, painted_size);
        };
        view->on_url_change = [this, id](URL::URL const& url) {
            // NB: An address too long for one message must still replace the one shown, or the page would be read
            //     under the address of the site before it. It is cut short where its origin stays whole, and is the
            //     origin alone otherwise (a user name long enough to push the host off).
            auto text = url.serialize();
            auto shown = text.bytes_as_string_view();
            auto origin = url.origin().serialize();
            if (shown.length() > LB_EMBED_TEXT_MAX) {
                if (url.origin().is_opaque() || shown.starts_with(origin.bytes_as_string_view()))
                    shown = truncate_utf8(shown, LB_EMBED_TEXT_MAX);
                else
                    shown = origin.bytes_as_string_view();
            }
            m_host.send_text(id, LB_EMBED_URL, shown);
        };
        view->on_title_change = [this, id](Utf16String const& title) {
            auto text = title.to_utf8();
            m_host.send_text(id, LB_EMBED_TITLE, truncate_utf8(text.bytes_as_string_view(), 4096));
        };
        view->on_load_start = [this, id, raw_view] {
            raw_view->forget_scroll_steps();
            raw_view->keep_full_frame_rate();
            m_host.send_flags(id, LB_EMBED_LOADING, true);
        };
        view->on_load_finish = [this, id](URL::URL const&) { m_host.send_flags(id, LB_EMBED_LOADING, false); };
        view->on_top_level_navigation_commit = [this, id] { m_host.send_flags(id, LB_EMBED_COMMIT, true); };
        view->on_input_method_state_change = [this, id, raw_view] {
            m_host.send_flags(id, LB_EMBED_TEXT_INPUT, raw_view->input_method_state().is_enabled);
        };
        view->on_web_content_crashed = [this, id, raw_view](auto) {
            raw_view->forget_scroll_steps();
            m_host.send_flags(id, LB_EMBED_CRASHED, true);
        };

        // The app's scripts in the page talk back through the console, the one way a page reaches us unasked.
        // NB: The engine sends a page's console messages only to a view that takes them, as DevTools does; the view
        //     takes them again from each process that comes to show the tab. Errors stay in the page.
        view->start_sending_console_output(true, false);
        view->on_console_message = [this, id](WebView::ConsoleOutput output) {
            auto const* log = output.output.get_pointer<WebView::ConsoleLog>();
            if (!log || log->arguments.size() != 2 || !log->arguments[0].is_string() || !log->arguments[1].is_string())
                return;
            if (log->arguments[0].as_string() != LB_EMBED_PAGE_MESSAGE_MARKER ""sv)
                return;
            // NB: Any script of the page can send these: far more than our own script ever does is left out.
            auto message = log->arguments[1].as_string().bytes_as_string_view();
            if (message.length() > 64 * KiB)
                return;
            m_host.send_text(id, LB_EMBED_PAGE_MESSAGE, message);
        };
        view->on_finish_handling_mouse_event = [raw_view](Web::MouseEvent const& event, Web::EventResult result) {
            raw_view->touch_event_finished(event, result);
        };
        view->on_received_js_console_result = [this, id](WebView::DebuggerValue result) {
            if (result.type != WebView::DebuggerValueType::String)
                return;
            auto text = result.text.to_utf8();
            m_host.send_text(id, LB_EMBED_SCRIPT_RESULT, text.bytes_as_string_view());
        };
        view->on_find_in_page = [this, id](size_t current_match_index, Optional<size_t> const& total_match_count) {
            auto total = total_match_count.has_value() ? static_cast<i32>(*total_match_count) : -1;
            m_host.send_numbers(id, LB_EMBED_FIND_RESULT, total == 0 ? 0 : static_cast<i32>(current_match_index) + 1, total);
        };
        view->on_request_select_dropdown = [this, id](u64 request_id, Gfx::IntRect, float, Vector<Web::HTML::SelectItem> items) {
            m_select_requests.set(id, request_id);
            JsonArray options;
            auto add_option = [&](Web::HTML::SelectItemOption const& option) {
                JsonObject entry;
                entry.set("id"sv, option.id);
                entry.set("label"sv, option.label.to_utf8());
                entry.set("selected"sv, option.selected);
                entry.set("disabled"sv, option.disabled);
                options.must_append(move(entry));
            };
            for (auto const& item : items) {
                item.visit(
                    [&](Web::HTML::SelectItemOption const& option) { add_option(option); },
                    [&](Web::HTML::SelectItemOptionGroup const& group) {
                        JsonObject heading;
                        heading.set("group"sv, group.label.to_utf8());
                        options.must_append(move(heading));
                        for (auto const& option : group.items)
                            add_option(option);
                    },
                    [](Web::HTML::SelectItemSeparator const&) {},
                    // NB: The suggestions of a text field's datalist, which a select has none of.
                    [](Web::HTML::DataListSuggestion const&) {});
            }
            auto text = options.serialized();
            // NB: A list the app cannot be sent is closed, unanswered menus would keep the page from opening another.
            if (text.bytes_as_string_view().length() > LB_EMBED_TEXT_MAX) {
                Core::deferred_invoke([this, id, request_id] {
                    if (auto view = m_views.get(id); view.has_value())
                        (*view)->select_dropdown_closed(request_id, {});
                });
                return;
            }
            m_host.send_text(id, LB_EMBED_SELECT_MENU, text.bytes_as_string_view());
        };

        // NB: A page that opens one of these waits for the answer, so each of them has to get one. The view we
        //     derive from only notes that a dialog is open, for WebDriver to answer.
        auto send_dialog = [this, id](lb_embed_dialog kind, Utf16String const& message, Utf16String const& default_text) {
            JsonObject dialog;
            // NB: Cut to what one message holds once escaped: the page waits until the dialog is answered.
            auto cut = [](Utf16String const& text, size_t length) {
                auto utf8 = text.to_utf8();
                return MUST(String::from_utf8(truncate_utf8(utf8.bytes_as_string_view(), length)));
            };
            dialog.set("message"sv, cut(message, 16 * KiB));
            dialog.set("default"sv, cut(default_text, 4 * KiB));
            auto text = dialog.serialized();
            m_host.send_text(id, LB_EMBED_DIALOG, text.bytes_as_string_view(), kind);
        };
        view->on_request_alert = [send_dialog](Utf16String const& message) { send_dialog(LB_EMBED_DIALOG_ALERT, message, {}); };
        view->on_request_confirm = [send_dialog](Utf16String const& message) { send_dialog(LB_EMBED_DIALOG_CONFIRM, message, {}); };
        view->on_request_prompt = [send_dialog](Utf16String const& message, Utf16String const& default_text) { send_dialog(LB_EMBED_DIALOG_PROMPT, message, default_text); };

        // The app paints the part of the screen it keeps the page out of (around a camera notch) in the page's colour.
        view->on_favicon_change = [this, id](Optional<Gfx::Bitmap const&> bitmap, Optional<URL::URL const&>) {
            String url;
            if (bitmap.has_value()) {
                // NB: An icon too large for one message is left out rather than cut short.
                auto png = Gfx::PNGWriter::encode(*bitmap);
                if (png.is_error())
                    return;
                auto base64 = encode_base64(png.value());
                if (base64.is_error() || base64.value().bytes().size() + 32 > LB_EMBED_TEXT_MAX)
                    return;
                url = MUST(String::formatted("data:image/png;base64,{}", base64.value()));
            }
            m_host.send_text(id, LB_EMBED_FAVICON, url.bytes_as_string_view());
        };
        view->on_theme_color_change = [this, id](Gfx::Color color) {
            auto text = color.alpha() ? color.to_utf16_string_without_alpha().to_utf8() : String {};
            m_host.send_text(id, LB_EMBED_PAGE_COLOR, text.bytes_as_string_view(), LB_EMBED_PAGE_COLOR_THEME);
        };
        view->on_page_background_color_change = [this, id](Gfx::Color color) {
            auto text = color.to_utf16_string_without_alpha().to_utf8();
            m_host.send_text(id, LB_EMBED_PAGE_COLOR, text.bytes_as_string_view(), LB_EMBED_PAGE_COLOR_BACKGROUND);
        };

        view->on_request_file_picker = [this, id](Web::HTML::FileFilter const&, Web::HTML::AllowMultipleFiles allow_multiple_files) {
            m_host.send_numbers(id, LB_EMBED_FILE_PICKER, allow_multiple_files == Web::HTML::AllowMultipleFiles::Yes);
        };
        view->on_request_color_picker = [this, id](Color current_color) {
            auto text = current_color.to_utf16_string_without_alpha().to_utf8();
            m_host.send_text(id, LB_EMBED_COLOR_PICKER, text.bytes_as_string_view());
        };

        // The page goes fullscreen within the view it has; the app hides everything around it.
        view->on_fullscreen_window = [this, id, raw_view] {
            raw_view->set_is_fullscreen(Web::ViewportIsFullscreen::Yes);
            raw_view->is_page_fullscreen = true;
            raw_view->keep_full_frame_rate();
            m_host.send_flags(id, LB_EMBED_FULLSCREEN, true);
        };
        view->on_exit_fullscreen_window = [this, id, raw_view] {
            raw_view->set_is_fullscreen(Web::ViewportIsFullscreen::No);
            raw_view->is_page_fullscreen = false;
            m_host.send_flags(id, LB_EMBED_FULLSCREEN, false);
        };
        // NB: The AudioServer tells which pages it hears, Web Audio and other processes' frames included. The indicator
        //     stays on for a few seconds after the last sound (WebView::TabIndicators::LINGER).
        view->on_tab_indicator_change = [this, id, raw_view](WebView::TabIndicator indicator, bool visible) {
            if (indicator != WebView::TabIndicator::PlayingAudio)
                return;
            raw_view->plays_audio = visible;
            if (raw_view->plays_audio)
                raw_view->keep_full_frame_rate();
            m_host.send_flags(id, LB_EMBED_MEDIA, raw_view->plays_audio, raw_view->holds_wake_lock);
        };
        view->on_screen_wake_lock_state_changed = [this, id, raw_view](Web::ScreenWakeLockState state) {
            raw_view->holds_wake_lock = state == Web::ScreenWakeLockState::Acquired;
            m_host.send_flags(id, LB_EMBED_MEDIA, raw_view->plays_audio, raw_view->holds_wake_lock);
        };

        // NB: The engine keeps to its own rules who may ask (the tab's site, from a secure page, and a frame only where
        //     the page lets it), and hands a position only to a page the user let have one. The app remembers the
        //     user's answer for the session, so the engine keeps none: a yes counts for now, a no is a dismissal.
        view->on_request_permission = [this, id](WebView::PermissionPromptRequest const& request, WebView::PermissionPromptCallback on_outcome) {
            auto name = MUST(String::from_utf8(Web::Permissions::to_string(request.name)));
            ask_permission(id, name, request.top_level_origin, [on_outcome = move(on_outcome)](bool granted) mutable {
                on_outcome(granted ? Web::Permissions::PromptOutcome::AllowOnce : Web::Permissions::PromptOutcome::Dismissed);
            });
        };

        // NB: As early as we learn where the tab is going. A link to another site has asked for its document
        //     by then, so that one request goes out with the previous site's options.
        view->on_prepare_page = [this, raw_view](WebView::WebContentPage& page) { apply_site_options(*raw_view, page, raw_view->url()); };
        view->add_navigation_listener({
            .on_load_start = [this, raw_view](URL::URL const& url) { apply_site_options(*raw_view, raw_view->page(), url); },
            .on_load_finish = {},
        });

        view->on_history_change = [this, id](bool can_go_back, bool can_go_forward) {
            m_host.send_flags(id, LB_EMBED_HISTORY, can_go_back, can_go_forward);
        };
    }

    void ask_permission(u32 view, String const& name, URL::Origin const& origin, Function<void(bool)> on_decided)
    {
        auto question = m_next_permission_question++;
        m_permission_answers.set(question, PermissionQuestion { view, move(on_decided) });
        JsonObject text;
        text.set("name"sv, name);
        text.set("origin"sv, origin.serialize());
        auto serialized = text.serialized();
        m_host.send_text(view, LB_EMBED_PERMISSION, serialized.bytes_as_string_view(), question);
    }

    static bool host_matches(StringView host, StringView entry)
    {
        return host == entry || (host.ends_with(entry) && host.length() > entry.length() && host[host.length() - entry.length() - 1] == '.');
    }

    // The user agent and scripting the site the view is going to gets. Everything else uses the engine's defaults.
    void apply_site_options(PresentedWebView& view, WebView::WebContentPage& page, URL::URL const& url)
    {
        // NB: data:, file: and about: URLs have no host, and asking for one aborts; they match no site.
        auto host = url.host().has_value() ? url.serialized_host().to_byte_string() : ByteString {};
        // The most specific entry wins: m.example.com over example.com.
        Optional<StringView> preset;
        size_t matched_length = 0;
        for (auto const& [site, name] : m_site_user_agents) {
            if (host_matches(host, site) && site.length() > matched_length) {
                preset = name;
                matched_length = site.length();
            }
        }
        if (!preset.has_value() && view.desktop_mode)
            preset = "Chrome Linux Desktop"sv;

        auto user_agent = Web::default_user_agent;
        auto compatibility_mode = "chrome"sv;
        if (preset.has_value()) {
            if (auto found = WebView::user_agents.get(*preset); found.has_value()) {
                user_agent = *found;
                compatibility_mode = preset->starts_with("Firefox"sv) ? "gecko"sv : preset->starts_with("Safari"sv) ? "webkit"sv : "chrome"sv;
            }
        }
        page.async_debug_request("spoof-user-agent"sv, user_agent);
        page.async_debug_request("navigator-compatibility-mode"sv, compatibility_mode);

        bool scripting = !any_of(m_no_script_sites, [&](auto const& site) { return host_matches(host, site); });
        page.async_debug_request("scripting"sv, scripting ? "on"sv : "off"sv);
    }

    // DuckDuckGo's autoconsent answers sites' cookie-consent dialogs with "reject" (scripts/fetch-autoconsent.sh).
    // The engine runs it in every http(s) document of every page, frames of other sites included, before the
    // document's own scripts (patch 0018), while cookie-banner blocking is on. Read once; empty if not shipped.
    static ByteString const& autoconsent_source()
    {
        static ByteString source = [] {
            auto path = LexicalPath::join(WebView::s_ladybird_resource_root, "iroise"sv, "autoconsent.js"sv);
            auto file = Core::File::open(path.string(), Core::File::OpenMode::Read);
            if (file.is_error()) {
                warnln("iroise: no autoconsent at {}: {}", path, file.error());
                return ByteString {};
            }
            auto contents = file.value()->read_until_eof();
            return contents.is_error() ? ByteString {} : ByteString { contents.value().bytes() };
        }();
        return source;
    }

    // An open audio stream keeps the phone from sleeping: PulseAudio holds a CPU keepalive for as long as any
    // stream plays, silent or not. Pages open one without meaning to, so this script, run like autoconsent:
    // - holds a Web Audio context made before the user's first tap suspended until that tap, as Chrome and
    //   Firefox do (upstream's AudioContext is "always allowed to start", see its FIXME);
    // - while the page is hidden (screen off, app or tab in the background), suspends its Web Audio contexts, as
    //   iOS does, and pauses its muted media (the engine plays muted media at volume 0, so the stream stays
    //   open); both come back when the page shows. Audible media keeps playing: that is the user's music.
    static constexpr auto audio_gate_source = R"js((function () {
    "use strict";
    if (window.__iroiseAudioGate)
        return;
    try { Object.defineProperty(window, "__iroiseAudioGate", { value: true }); } catch (e) {}

    var hidden = function () { return document.visibilityState === "hidden"; };
    var onHide = [], onShow = [];

    var NativeContext = window.AudioContext;
    if (typeof NativeContext === "function") {
        var proto = NativeContext.prototype;
        var nativeSuspend = proto.suspend, nativeResume = proto.resume, nativeClose = proto.close;
        var contexts = new Set();   // every open context of this document
        var held = new Set();       // suspended until the first tap
        var asleep = new Set();     // suspended while the page is hidden
        var waiting = [];           // a page's resume() calls, settled once the context may run
        var pageSuspended = new WeakSet(); // suspended by the page itself: not ours to resume
        var tapped = false;
        var tapEvents = ["pointerup", "touchend", "mousedown", "keydown", "click"];

        var activated = function () {
            return tapped || !!(navigator.userActivation && navigator.userActivation.hasBeenActive);
        };
        var mayRun = function (context) { return !held.has(context) && !asleep.has(context); };
        var wake = function () {
            contexts.forEach(function (context) {
                if (mayRun(context) && context.state === "suspended" && !pageSuspended.has(context))
                    nativeResume.call(context).catch(function () {});
            });
            waiting = waiting.filter(function (w) {
                if (!mayRun(w[0]))
                    return true;
                nativeResume.call(w[0]).then(w[1], w[2]);
                return false;
            });
        };
        var onTap = function (event) {
            if (!event.isTrusted || tapped)
                return;
            tapped = true;
            tapEvents.forEach(function (type) { removeEventListener(type, onTap, true); });
            held.clear();
            wake();
        };
        tapEvents.forEach(function (type) { addEventListener(type, onTap, true); });

        onHide.push(function () {
            contexts.forEach(function (context) {
                if (context.state === "running") {
                    asleep.add(context);
                    nativeSuspend.call(context).catch(function () {});
                }
            });
        });
        onShow.push(function () {
            asleep.clear();
            wake();
        });

        var AudioContext = function AudioContext() {
            if (!new.target)
                return NativeContext.apply(this, arguments);
            var context = Reflect.construct(NativeContext, arguments, new.target);
            contexts.add(context);
            if (!activated())
                held.add(context);
            if (hidden())
                asleep.add(context);
            if (!mayRun(context))
                nativeSuspend.call(context).catch(function () {});
            return context;
        };
        AudioContext.prototype = proto;
        Object.setPrototypeOf(AudioContext, NativeContext);
        try { Object.defineProperty(proto, "constructor", { value: AudioContext, writable: true, configurable: true }); } catch (e) {}

        // Like Chrome: a page's resume() before the first tap (or, here, while hidden) settles once the context runs.
        proto.resume = function () {
            pageSuspended.delete(this);
            if (contexts.has(this) && !mayRun(this)) {
                var context = this;
                return new Promise(function (resolve, reject) { waiting.push([context, resolve, reject]); });
            }
            return nativeResume.apply(this, arguments);
        };
        proto.suspend = function () {
            pageSuspended.add(this);
            asleep.delete(this);
            return nativeSuspend.apply(this, arguments);
        };
        proto.close = function () {
            contexts.delete(this);
            held.delete(this);
            asleep.delete(this);
            return nativeClose.apply(this, arguments);
        };

        if (window.webkitAudioContext === NativeContext)
            window.webkitAudioContext = AudioContext;
        window.AudioContext = AudioContext;
    }

    var pausedWhileHidden = [];
    onHide.push(function () {
        document.querySelectorAll("video, audio").forEach(function (media) {
            if (!media.paused && (media.muted || media.volume === 0)) {
                media.pause();
                pausedWhileHidden.push(media);
            }
        });
    });
    onShow.push(function () {
        pausedWhileHidden.splice(0).forEach(function (media) {
            if (media.isConnected && media.paused)
                media.play().catch(function () {});
        });
    });

    document.addEventListener("visibilitychange", function () {
        (hidden() ? onHide : onShow).forEach(function (f) { f(); });
    }, true);
})();)js"sv;

    void apply_user_scripts()
    {
        Vector<ByteString> scripts;
        scripts.append(ByteString { audio_gate_source });
        if (m_block_cookie_banners && !autoconsent_source().is_empty())
            scripts.append(autoconsent_source());
        WebView::Application::the().set_user_scripts(move(scripts));
    }

    void set_site_options(StringView text)
    {
        m_site_user_agents.clear();
        m_no_script_sites.clear();
        auto json = JsonValue::from_string(text);
        if (json.is_error() || !json.value().is_object())
            return;
        auto const& options = json.value().as_object();
        if (auto user_agents = options.get_object("userAgents"sv); user_agents.has_value()) {
            user_agents->for_each_member([&](String const& host, JsonValue const& name) {
                if (name.is_string())
                    m_site_user_agents.set(host.to_byte_string(), name.as_string().to_byte_string());
            });
        }
        if (auto hosts = options.get_array("noScript"sv); hosts.has_value()) {
            hosts->for_each([&](JsonValue const& host) {
                if (host.is_string())
                    m_no_script_sites.append(host.as_string().to_byte_string());
            });
        }
        for (auto& [id, view] : m_views)
            apply_site_options(*view, view->page(), view->url());
    }

    void send_key(PresentedWebView& view, Web::UIEvents::KeyCode key, u32 code_point)
    {
        for (auto type : { Web::KeyEvent::Type::KeyDown, Web::KeyEvent::Type::KeyUp }) {
            Web::KeyEvent event {};
            event.type = type;
            event.key = key;
            event.code_point = code_point;
            event.should_insert_text = type == Web::KeyEvent::Type::KeyDown && code_point != 0;
            view.enqueue_input_event(move(event));
        }
    }

    // The engine has Brave's adblock engine and a set of filter list subscriptions built in, all switched off
    // until someone asks. These turn the app's two switches into which lists are on: the engine's own, and those
    // Atlantic used that it does not have, added once as subscriptions of our own.
    struct ExtraList {
        StringView name;
        StringView url;
    };
    static constexpr StringView ublock_lists_url = "https://raw.githubusercontent.com/uBlockOrigin/uAssets/master/filters/"sv;
    static constexpr StringView anti_circumvention_url = "https://gitlab.com/eyeo/anti-cv/abp-filters-anti-cv/-/raw/master/"sv;

    // uBlock Origin's lists, named by what their index files (filters.txt, annoyances.txt) include: the engine does
    // not follow !#include. Their scriptlets (+js) are not run, but their network and hiding rules are.
    static constexpr Array<ExtraList, 11> ad_lists { {
        { "uBlock filters"sv, "filters-general.txt"sv },
        { "uBlock filters 2020"sv, "filters-2020.txt"sv },
        { "uBlock filters 2021"sv, "filters-2021.txt"sv },
        { "uBlock filters 2022"sv, "filters-2022.txt"sv },
        { "uBlock filters 2023"sv, "filters-2023.txt"sv },
        { "uBlock filters 2024"sv, "filters-2024.txt"sv },
        { "uBlock filters 2025"sv, "filters-2025.txt"sv },
        { "uBlock filters 2026"sv, "filters-2026.txt"sv },
        { "uBlock filters for mobile"sv, "filters-mobile.txt"sv },
        { "uBlock annoyances"sv, "annoyances-others.txt"sv },
        { "Anti-circumvention"sv, "distribution/abp-filters-core.txt"sv },
    } };
    static constexpr ExtraList cookie_list { "uBlock cookie notices"sv, "annoyances-cookies.txt"sv };

    // A language's lists: the engine's list of its sites' ads, and eyeo's list against sites that defeat blockers in
    // it (english.txt, french.txt, ...). Both are worth having only for someone who reads that language.
    struct LanguageLists {
        StringView language;
        StringView engine_list;
        StringView anti_circumvention;
    };
    static constexpr Array<LanguageLists, 33> language_lists { {
        { "ar"sv, "listeAR"sv, "arabic"sv },
        { "be"sv, "ruAdList"sv, "russian"sv },
        { "bg"sv, "bulgarianList"sv, "bulgarian"sv },
        { "cs"sv, "easyListCzechAndSlovak"sv, "czech"sv },
        { "da"sv, "nordicFilters"sv, "nordic"sv },
        { "de"sv, "easyListGermany"sv, "german"sv },
        { "en"sv, {}, "english"sv },
        { "es"sv, "easyListSpanish"sv, "spanish"sv },
        { "fi"sv, "nordicFilters"sv, "nordic"sv },
        { "fr"sv, "listeFR"sv, "french"sv },
        { "he"sv, "easyListHebrew"sv, "hebrew"sv },
        { "hi"sv, "indianList"sv, "indian"sv },
        { "hu"sv, {}, "hungarian"sv },
        { "id"sv, "abpindo"sv, "indonesian"sv },
        { "is"sv, "nordicFilters"sv, "nordic"sv },
        { "it"sv, "easyListItaly"sv, "italian"sv },
        { "ko"sv, "koreanList"sv, {} },
        { "lt"sv, "easyListLithuania"sv, "lithuanian"sv },
        { "lv"sv, "latvianList"sv, "latvian"sv },
        { "ms"sv, "abpindo"sv, {} },
        { "nb"sv, "nordicFilters"sv, "nordic"sv },
        { "nl"sv, "easyListDutch"sv, "dutch"sv },
        { "nn"sv, "nordicFilters"sv, "nordic"sv },
        { "pl"sv, "easyListPolish"sv, "polish"sv },
        { "pt"sv, "easyListPortuguese"sv, "portuguese"sv },
        { "ro"sv, "roList"sv, "romanian"sv },
        { "ru"sv, "ruAdList"sv, "russian"sv },
        { "sk"sv, "easyListCzechAndSlovak"sv, "czech"sv },
        { "sv"sv, "nordicFilters"sv, "nordic"sv },
        { "ta"sv, "indianList"sv, "tamil"sv },
        { "tr"sv, {}, "turkish"sv },
        { "uk"sv, "ruAdList"sv, "russian"sv },
        { "vi"sv, "abpvn"sv, "vietnamese"sv },
    } };

    // A subscription of ours by its address: the one already in the settings, or a new one.
    static String subscription(StringView name, String const& url)
    {
        auto& settings = WebView::Application::settings();
        for (auto const& list : settings.content_blocker_lists()) {
            if (!list.built_in && list.url.has_value() && list.url->serialize() == url)
                return list.identifier;
        }
        return settings.add_content_blocker_list(MUST(String::from_utf8(name)), URL::Parser::basic_parse(url));
    }

    void apply_content_blocking()
    {
        auto& settings = WebView::Application::settings();

        auto locale = Core::Environment::get("LANG"sv).value_or({});
        auto language = locale.substring_view(0, min(locale.length(), locale.find('_').value_or(locale.length())));

        for (auto list : { "easyList"sv, "easyPrivacy"sv, "adblockWarningRemoval"sv, "fanboyAnnoyances"sv, "fanboySocial"sv })
            settings.set_content_blocker_list_enabled(list, m_block_ads);
        for (auto const& list : ad_lists) {
            auto base = list.url.starts_with("distribution/"sv) ? anti_circumvention_url : ublock_lists_url;
            settings.set_content_blocker_list_enabled(subscription(list.name, MUST(String::formatted("{}{}", base, list.url))), m_block_ads);
        }

        // NB: Every language's lists are switched, so that one left on by an earlier language goes off. Languages
        //     share some lists (the Nordic ones), so a list is on if the phone's language uses it. English sites
        //     are everybody's, so their anti-circumvention list is always on.
        auto uses = [&](auto member, StringView list) {
            return any_of(language_lists, [&](auto const& entry) { return entry.language == language && entry.*member == list; });
        };
        for (auto const& entry : language_lists) {
            if (!entry.engine_list.is_empty())
                settings.set_content_blocker_list_enabled(entry.engine_list, m_block_ads && uses(&LanguageLists::engine_list, entry.engine_list));
            if (entry.anti_circumvention.is_empty())
                continue;
            auto url = MUST(String::formatted("{}{}.txt", anti_circumvention_url, entry.anti_circumvention));
            bool on = m_block_ads && (entry.anti_circumvention == "english"sv || uses(&LanguageLists::anti_circumvention, entry.anti_circumvention));
            // Only a list someone needs is subscribed to at all.
            bool subscribed = any_of(settings.content_blocker_lists(), [&](auto const& list) { return list.url.has_value() && list.url->serialize() == url; });
            if (on || subscribed)
                settings.set_content_blocker_list_enabled(subscription(MUST(String::formatted("Anti-circumvention ({})", entry.anti_circumvention)), url), on);
        }

        settings.set_content_blocker_list_enabled("easyListCookie"sv, m_block_cookie_banners);
        settings.set_content_blocker_list_enabled(subscription(cookie_list.name, MUST(String::formatted("{}{}", ublock_lists_url, cookie_list.url))), m_block_cookie_banners);
        settings.set_content_blocker_enabled(m_block_ads || m_block_cookie_banners);
        apply_custom_filters();

        // NB: A list that was just switched on has never been downloaded. The engine fetches lists when updates
        //     are switched on, and then daily, so switching updates off and on again fetches what is missing
        //     (lists fetched within the last day are left alone). Switching off cancels a download in progress,
        //     and the engine only clears that up on a later turn of the event loop, where a request to start
        //     again would be dropped. So the two halves are spread over two timers, which also folds the app's
        //     two switches arriving together into one round of downloads.
        if (!m_restart_list_updates_timer) {
            m_restart_list_updates_timer = Core::Timer::create_single_shot(AK::Duration::from_milliseconds(500), [this] {
                WebView::Application::settings().set_filter_list_updates_enabled(false);
                m_resume_list_updates_timer->restart();
            });
            m_resume_list_updates_timer = Core::Timer::create_single_shot(AK::Duration::from_milliseconds(500), [this] {
                if (m_block_ads || m_block_cookie_banners)
                    WebView::Application::settings().set_filter_list_updates_enabled(true);
            });
        }
        m_resume_list_updates_timer->stop();
        m_restart_list_updates_timer->restart();
    }

    // Rules of our own for what the lists miss, found on the phone (Atlantic's atlantic-extra.txt), on top of the
    // app's per-site exceptions.
    static constexpr StringView extra_ad_filters =
        // jeuxvideo.com's ad library mutates the page on a ~74 Hz timer, forcing restyle, layout and repaint while
        // idle: forum threads scrolled at ~2 fps.
        "||getjad.io^\n"
        "||getjan.io^\n"
        // Reddit's "get the app" sheet, which the lists only hide with a selector the engine cannot honour.
        "reddit.com##.configured-xpromo\n"
        // A tap on a video went first to the site's own ad click tracker, which redirects to rotating casino
        // pages. $document, since untyped path rules do not match top-level navigations.
        "||pornhub.com/_xa/deep_click$document\n"
        "||youporn.com/_xa/deep_click$document\n"
        "||redtube.com/_xa/deep_click$document\n"
        "||tube8.com/_xa/deep_click$document\n"
        "||pornhub.com/_xa/deep_click\n"
        "||youporn.com/_xa/deep_click\n"
        "||redtube.com/_xa/deep_click\n"
        "||tube8.com/_xa/deep_click\n"
        "||epicrespin.com^\n"
        "||epicbet.com^\n"sv;

    void apply_custom_filters()
    {
        StringBuilder filters;
        if (m_block_ads)
            filters.append(extra_ad_filters);
        filters.append(m_app_filters);
        WebView::Application::settings().set_custom_content_blocker_filters(MUST(filters.to_string()));
    }

    void handle(lb_embed_header const& header, StringView text)
    {
        if (header.type == LB_EMBED_SET_AD_BLOCKING || header.type == LB_EMBED_SET_COOKIE_BANNER_BLOCKING) {
            auto& flag = header.type == LB_EMBED_SET_AD_BLOCKING ? m_block_ads : m_block_cookie_banners;
            if (flag != (header.a != 0)) {
                flag = header.a != 0;
                apply_content_blocking();
                // NB: Pages already open start or stop answering consent dialogs from their next document on.
                apply_user_scripts();
            }
            return;
        }
        if (header.type == LB_EMBED_SET_GLOBAL_PRIVACY_CONTROL) {
            // NB: Open pages pick the change up through the settings' observers.
            WebView::Application::settings().set_global_privacy_control(header.a ? WebView::GlobalPrivacyControl::Yes : WebView::GlobalPrivacyControl::No);
            return;
        }
        if (header.type == LB_EMBED_SET_DARK_MODE) {
            m_dark_mode = header.a != 0;
            // NB: Every page that comes to host a tab gets the application's colour scheme again
            //     (Application::apply_view_options), so a view's own setting would last until its next navigation.
            //     The application takes its own from the settings, and passes a change on to every view.
            auto appearance = WebView::Application::settings().appearance();
            appearance.website_color_scheme = m_dark_mode ? WebView::ThemePreference::Dark : WebView::ThemePreference::Light;
            WebView::Application::settings().set_appearance(appearance);
            return;
        }
        if (header.type == LB_EMBED_SET_BLOCKER_FILTERS) {
            m_app_filters = String::from_utf8_with_replacement_character(text);
            apply_custom_filters();
            return;
        }
        if (header.type == LB_EMBED_EXTENSIONS_LIST) {
            send_extensions();
            return;
        }
        if (header.type == LB_EMBED_EXTENSION_INSTALL) {
            WebView::Application::the().begin_extension_install(text);
            return;
        }
        if (header.type == LB_EMBED_EXTENSION_SET_ENABLED) {
            WebView::Application::the().set_installed_extension_enabled(text, header.a != 0);
            send_extensions();
            return;
        }
        if (header.type == LB_EMBED_EXTENSION_REMOVE) {
            WebView::Application::the().remove_installed_extension(text);
            send_extensions();
            return;
        }
        if (header.type == LB_EMBED_EXTENSION_ANSWER) {
            if (header.b == LB_EMBED_EXTENSION_PROMPT_INSTALL)
                WebView::Application::the().answer_extension_install(static_cast<u64>(header.a), header.c != 0);
            else
                WebView::Application::the().answer_extension_permission_prompt(static_cast<u64>(header.a), header.c != 0);
            send_extensions();
            return;
        }
        if (header.type == LB_EMBED_EXTENSION_CLICK || header.type == LB_EMBED_EXTENSION_OPTIONS) {
            auto tab = m_views.get(m_current_view);
            if (!tab.has_value())
                return;
            auto result = header.type == LB_EMBED_EXTENSION_CLICK
                ? WebView::ExtensionActions::click(**tab, text)
                : WebView::ExtensionActions::open_options_page(**tab, text);
            if (result.is_error())
                send_extension_notice("Couldn’t open the extension"_string, result.error());
            return;
        }
        if (header.type == LB_EMBED_DOWNLOAD_START) {
            start_download(text, header.a ? WebView::IsPrivate::Yes : WebView::IsPrivate::No);
            return;
        }
        if (header.type == LB_EMBED_DOWNLOAD_CANCEL) {
            WebView::Application::the().file_downloader().cancel_download(static_cast<u64>(header.a));
            return;
        }
        if (header.type == LB_EMBED_CLEAR_DATA) {
            // NB: Private views keep their session alive until they are gone; the next private tab starts afresh.
            if (header.a & LB_EMBED_CLEAR_PRIVATE_SESSION)
                WebView::Application::the().reset_private_browsing_session();
            if (!(header.a & (LB_EMBED_CLEAR_CACHE | LB_EMBED_CLEAR_SITE_DATA)))
                return;
            WebView::Application::ClearBrowsingDataOptions options;
            if (header.a & LB_EMBED_CLEAR_CACHE)
                options.delete_cached_files = WebView::Application::ClearBrowsingDataOptions::Delete::Yes;
            if (header.a & LB_EMBED_CLEAR_SITE_DATA)
                options.delete_site_data = WebView::Application::ClearBrowsingDataOptions::Delete::Yes;
            (void)WebView::Application::the().clear_browsing_data(options);
            return;
        }
        if (header.type == LB_EMBED_SET_SITE_OPTIONS) {
            set_site_options(text);
            return;
        }
        if (header.type == LB_EMBED_PERMISSION_DECIDED) {
            if (auto question = m_permission_answers.take(header.a); question.has_value())
                question->on_decided(header.b != 0);
            return;
        }
        if (header.type == LB_EMBED_GEOLOCATION_POSITION) {
            if (AppGeolocationProvider::s_the)
                AppGeolocationProvider::s_the->position_arrived(header.a, header.b, text);
            return;
        }
        if (header.type == LB_EMBED_CREATE_VIEW) {
            create_view(header.view, { header.a, header.b }, max(header.scale, 1.0), header.c ? WebView::IsPrivate::Yes : WebView::IsPrivate::No);
            return;
        }
        PresentedWebView* found = nullptr;
        if (auto tab = m_views.get(header.view); tab.has_value())
            found = *tab;
        else if (auto popup = m_popup_views.get(header.view); popup.has_value())
            found = *popup;
        if (!found)
            return;
        auto& view = *found;

        switch (header.type) {
        case LB_EMBED_DESTROY_VIEW:
            // NB: Questions it still had will not be answered; their pages go with it.
            m_permission_answers.remove_all_matching([&](auto, auto const& question) { return question.view == header.view; });
            close_popup_of(header.view);
            // NB: A popup's view is gone with its popup by now.
            if (!m_views.contains(header.view))
                break;
            m_views.remove(header.view);
            m_select_requests.remove(header.view);
            report_window();
            break;
        case LB_EMBED_LOAD:
            if (auto url = WebView::sanitize_url(text); url.has_value()) {
                apply_site_options(view, view.page(), *url);
                view.load_from_browser_ui(*url);
            }
            break;
        case LB_EMBED_TOUCH: {
            PresentedWebView::TouchPhase phase;
            if (header.a == LB_EMBED_TOUCH_DOWN)
                phase = PresentedWebView::TouchPhase::Down;
            else if (header.a == LB_EMBED_TOUCH_MOTION)
                phase = PresentedWebView::TouchPhase::Motion;
            else if (header.a == LB_EMBED_TOUCH_UP)
                phase = PresentedWebView::TouchPhase::Up;
            else if (header.a == LB_EMBED_TOUCH_CANCEL)
                phase = PresentedWebView::TouchPhase::Cancel;
            else
                break;
            view.handle_touch(phase, header.b, { header.c, header.d });
            break;
        }
        case LB_EMBED_RESIZE:
            if (header.a > 0 && header.b > 0)
                view.resize({ header.a, header.b }, max(header.scale, 1.0));
            break;
        case LB_EMBED_EXIT_FULLSCREEN:
            view.exit_fullscreen();
            break;
        case LB_EMBED_SET_DESKTOP_MODE:
            view.desktop_mode = header.a != 0;
            apply_site_options(view, view.page(), view.url());
            break;
        case LB_EMBED_GO_BACK:
            view.traverse_the_history_by_delta(-1);
            break;
        case LB_EMBED_GO_FORWARD:
            view.traverse_the_history_by_delta(1);
            break;
        case LB_EMBED_RELOAD:
            view.reload();
            break;
        case LB_EMBED_STOP:
            view.stop_loading();
            break;
        case LB_EMBED_COLLECT_GARBAGE:
            // NB: The same request as upstream's debug menu, so no patch to carry.
            view.debug_request("collect-garbage"sv);
            break;
        case LB_EMBED_SET_VISIBLE:
            view.is_shown = header.a != 0;
            view.set_system_visibility_state(header.a ? Web::HTML::VisibilityState::Visible : Web::HTML::VisibilityState::Hidden);
            view.set_has_system_focus(header.a != 0);
            if (header.a && m_views.contains(header.view) && header.view != m_current_view) {
                // NB: A popup belongs to the tab it was opened on.
                close_popup_of(m_current_view);
                m_current_view = header.view;
                report_window();
            }
            break;
        case LB_EMBED_RUN_SCRIPT:
            view.js_console_input(String::from_utf8_with_replacement_character(text));
            break;
        case LB_EMBED_FIND:
            switch (header.a) {
            case LB_EMBED_FIND_START:
                view.find_in_page(Utf16String::from_utf8(text), CaseSensitivity::CaseInsensitive);
                break;
            case LB_EMBED_FIND_NEXT:
                view.find_in_page_next_match();
                break;
            case LB_EMBED_FIND_PREVIOUS:
                view.find_in_page_previous_match();
                break;
            default:
                view.find_in_page_end();
                break;
            }
            break;
        case LB_EMBED_CONTEXT_MENU:
            // NB: Only with an extension to ask for: the page hears of it as a right click.
            if (!WebView::Application::extension_registry().extensions().is_empty())
                view.request_extension_menu({ header.c, header.d });
            break;
        case LB_EMBED_CONTEXT_MENU_CLICK:
            if (auto item = text.to_number<u64>(); item.has_value())
                WebView::ExtensionMenus::click(view, *item, 0);
            break;
        case LB_EMBED_SELECT_MENU_CLOSED:
            view.select_dropdown_closed(m_select_requests.get(header.view).value_or(0), header.a >= 0 ? Optional<u32> { static_cast<u32>(header.a) } : Optional<u32> {});
            break;
        case LB_EMBED_DIALOG_CLOSED:
            switch (header.b) {
            case LB_EMBED_DIALOG_ALERT:
                view.alert_closed();
                break;
            case LB_EMBED_DIALOG_CONFIRM:
                view.confirm_closed(header.a != 0);
                break;
            default:
                view.prompt_closed(header.a != 0 ? Optional<Utf16String> { Utf16String::from_utf8(text) } : Optional<Utf16String> {});
                break;
            }
            break;
        case LB_EMBED_FILE_PICKER_CLOSED: {
            Vector<Web::HTML::SelectedFile> files;
            text.for_each_split_view('\n', SplitBehavior::Nothing, [&](StringView path) {
                if (auto file = WebView::create_selected_file(path); !file.is_error())
                    files.append(file.release_value());
                else
                    warnln("iroise: cannot open the chosen file {}: {}", path, file.error());
            });
            view.file_picker_closed(move(files));
            break;
        }
        case LB_EMBED_COLOR_PICKED:
            view.color_picker_update(header.a ? Gfx::Color::from_string(text) : Optional<Gfx::Color> {}, Web::HTML::ColorPickerUpdateState::Closed);
            break;
        case LB_EMBED_PINCH:
            view.keep_full_frame_rate();
            view.handle_pinch({ header.c, header.d }, header.scale);
            break;
        case LB_EMBED_COMMIT_TEXT:
            view.keep_full_frame_rate();
            view.commit_text_from_input_method(Utf16String::from_utf8(text), -header.a, header.a);
            break;
        case LB_EMBED_COMPOSE_TEXT:
            if (text.is_empty())
                view.unmark_text_from_input_method();
            else
                view.set_marked_text_from_input_method(Utf16String::from_utf8(text));
            break;
        case LB_EMBED_KEY:
            view.keep_full_frame_rate();
            switch (header.a) {
            case LB_EMBED_KEY_BACKSPACE:
                send_key(view, Web::UIEvents::KeyCode::Key_Backspace, 0);
                break;
            case LB_EMBED_KEY_RETURN:
                send_key(view, Web::UIEvents::KeyCode::Key_Return, '\n');
                break;
            case LB_EMBED_KEY_TAB:
                send_key(view, Web::UIEvents::KeyCode::Key_Tab, '\t');
                break;
            case LB_EMBED_KEY_LEFT:
                send_key(view, Web::UIEvents::KeyCode::Key_Left, 0);
                break;
            case LB_EMBED_KEY_RIGHT:
                send_key(view, Web::UIEvents::KeyCode::Key_Right, 0);
                break;
            case LB_EMBED_KEY_UP:
                send_key(view, Web::UIEvents::KeyCode::Key_Up, 0);
                break;
            case LB_EMBED_KEY_DOWN:
                send_key(view, Web::UIEvents::KeyCode::Key_Down, 0);
                break;
            case LB_EMBED_KEY_DELETE:
                send_key(view, Web::UIEvents::KeyCode::Key_Delete, 0);
                break;
            case LB_EMBED_KEY_ESCAPE:
                send_key(view, Web::UIEvents::KeyCode::Key_Escape, 0);
                break;
            default:
                break;
            }
            break;
        default:
            break;
        }
    }

    EmbeddedHost& m_host;
    Core::AnonymousBuffer m_theme;
    HashMap<u32, NonnullOwnPtr<PresentedWebView>> m_views;
    // The select menu each view's page last asked for, which the app's answer is for.
    HashMap<u32, u64> m_select_requests;
    // The popups of extensions' toolbar buttons, which the popups own, and the view ids of the tabs they are part of.
    HashMap<u32, PresentedWebView*> m_popup_views;
    HashMap<u32, u64> m_popup_owners;
    // The view of the tab the app last showed.
    u32 m_current_view { 0 };
    bool m_block_ads { false };
    bool m_block_cookie_banners { false };
    // The per-site exceptions the app sends (LB_EMBED_SET_BLOCKER_FILTERS).
    String m_app_filters;
    bool m_dark_mode { false };
    // The downloads the app knows of, and when it last heard of each.
    HashMap<u64, MonotonicTime> m_reported_downloads;
    RefPtr<Core::Timer> m_restart_list_updates_timer;
    RefPtr<Core::Timer> m_resume_list_updates_timer;
    // What to do with the user's answer to each question still open, and which view asked.
    struct PermissionQuestion {
        u32 view { 0 };
        Function<void(bool)> on_decided;
    };
    HashMap<i32, PermissionQuestion> m_permission_answers;
    // Sites the user gave a user agent of their own (host to preset name), and sites without scripts.
    HashMap<ByteString, ByteString> m_site_user_agents;
    Vector<ByteString> m_no_script_sites;
    i32 m_next_permission_question { 1 };
    u32 m_next_engine_view { LB_EMBED_FIRST_ENGINE_VIEW };
};

}

ErrorOr<int> ladybird_main(Main::Arguments arguments)
{
    AK::set_rich_debug_enabled(true);

    // NB: Before the application reads its settings, which only keep geolocation on with a provider in place.
    Core::GeolocationProvider::set_provider_functions(Ladybird::AppGeolocationProvider::create, Ladybird::AppGeolocationProvider::is_available);

    auto app = TRY(Ladybird::Application::create(arguments));

    auto socket_path = Core::Environment::get(StringView { LB_EMBED_SOCKET_ENVIRONMENT_VARIABLE, strlen(LB_EMBED_SOCKET_ENVIRONMENT_VARIABLE) });
    if (!socket_path.has_value())
        return Error::from_string_literal("The engine runs embedded by the browser (" LB_EMBED_SOCKET_ENVIRONMENT_VARIABLE ")");

    auto host = TRY(Ladybird::EmbeddedHost::connect(ByteString { *socket_path }));
    host->on_disconnect = [] {
        Ladybird::AppGeolocationProvider::s_host = nullptr;
        Core::EventLoop::current().quit(0);
    };
    Ladybird::AppGeolocationProvider::s_host = host.ptr();
    // The browser has no language setting of its own, so pages follow the phone, also in a profile made before the
    // engine asked for the phone's languages (those say English) and after the user changes the phone's language.
    if (auto languages = Ladybird::phone_languages(); !languages.is_empty() && languages != WebView::Application::settings().languages())
        WebView::Application::settings().set_languages(move(languages));
    // NB: The engine fetches a large download over several connections at once, in byte ranges. On a phone that
    //     gains little, and the last range sometimes never completes, which leaves the file unfinished for good.
    WebView::Application::settings().set_config_variable(WebView::ConfigVariableID::MaximumConnectionsPerDownload, 1);
    // NB: A site whose certificate fails gets the engine's warning page (about:certificate), where the user may trust
    //     it until the browser closes. Upstream offers neither unless told to.
    WebView::Application::settings().set_config_variable(WebView::ConfigVariableID::OfferToTrustSelfSignedCertificates, true);
    WebView::Application::settings().set_config_variable(WebView::ConfigVariableID::OfferToTrustInvalidCertificates, true);
    Ladybird::EmbeddedViews views { *host, TRY(Ladybird::load_theme()) };
    auto memory_guard = Ladybird::start_memory_guard([&views] { return views.any_shown(); });
    return app->execute();
}
